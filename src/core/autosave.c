/**
 * @file autosave.c
 * @brief Periodic copies of unsaved buffers, and recovering them
 * @details See autosave.h for the behaviour. The copy is written next to
 * its final name and renamed into place, so a crash while autosaving
 * leaves the previous copy intact.
 */

#include "core/autosave.h"
#include "buffer/buffer.h"
#include "core/data.h"
#include "core/editor_op.h"
#include "core/file_io.h"
#include "base/galloc.h"
#include "core/input.h"
#include "os/os.h"
#include "core/terminal.h"
#include "base/utf8.h"
#include "base/utils.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

extern EditorConfig E;

// The tick runs every ~50ms; buffers are only looked at once a second.
static time_t s_last_scan = 0;
// Whether the last copy failed, to say so once and not every interval.
static int s_failing = 0;

/**
 * @brief Whether `buf` is something autosave should copy at all.
 */
static int autosaveApplies(const struct buffer_t *buf) {
  return buf && buf->type == FILE_BUFF && buf->state == READ_AND_WRITE &&
         buf->fullname != NULL;
}

// A file name holds 255 bytes on the usual file systems, and the copy is
// written as "<name>.tmp" first.
#define AUTOSAVE_NAME_MAX 251
// What the end of a long path keeps of itself in the copy's name.
#define AUTOSAVE_TAIL 150

/** @brief FNV-1a of `s`, to tell apart long paths that end alike. */
static unsigned long long autosaveHash(const char *s) {
  unsigned long long h = 1469598103934665603ULL;
  for (; *s; s++)
    h = (h ^ (unsigned char)*s) * 1099511628211ULL;
  return h;
}

/** @brief The last `max` bytes of `s` or a little less: whole characters. */
static const char *autosaveTail(const char *s, size_t max) {
  const size_t len = strlen(s);
  if (len > max)
    s += len - max;
  while ((*s & 0xC0) == 0x80)
    s++;
  return s;
}

/**
 * @brief ~/.narval/autosave/<fullname with / \ : replaced by !>.
 * @details A path too long for one file name keeps its end, after a hash of
 * the whole of it.
 * @return galloc'd path, or NULL.
 */
static char *autosavePath(const struct buffer_t *buf) {
  char *full;
  char *p;
  char *path;
  char *home;

  if (!buf->fullname)
    return NULL;
  full = (char *)utf8ToString(buf->fullname);
  if (!full)
    return NULL;
  home = os_home_dir();
  if (!home) {
    gfree(full);
    return NULL;
  }
  for (p = full; *p; p++)
    if (*p == '/' || *p == '\\' || *p == ':')
      *p = '!';
  if (strlen(full) <= AUTOSAVE_NAME_MAX)
    path = utilFormat("%s/.narval/autosave/%s", home, full);
  else
    path = utilFormat("%s/.narval/autosave/%016llx-%s", home,
                      autosaveHash(full), autosaveTail(full, AUTOSAVE_TAIL));
  gfree(full);
  gfree(home);
  return path;
}

void autosaveWrite(struct buffer_t *buf) {
  char *path;
  char *tmp;
  char *dir;
  char err[256];
  FILE *f;
  int ok;
  char *home;

  if (!autosaveApplies(buf))
    return;
  home = os_home_dir();
  if (!home)
    return;

  dir = utilFormat("%s/.narval/autosave", home);
  gfree(home);
  if (dir) {
    os_mkdirs(dir, err, sizeof(err));
    os_hand_back(dir); // under sudo, the user's ~/.narval/autosave
    gfree(dir);
  }

  path = autosavePath(buf);
  tmp = path ? utilFormat("%s.tmp", path) : NULL;
  if (!path || !tmp) {
    gfree(path);
    gfree(tmp);
    return;
  }

  f = fopen(tmp, "wb");
  ok = f != NULL && fileWriteRows(buf, f);
  if (f && fclose(f) != 0)
    ok = 0;

  // rename() over an existing file fails on Windows.
  if (ok) {
    remove(path);
    ok = rename(tmp, path) == 0;
  }
  if (!ok) {
    remove(tmp);
    logWarn("[autosave] couldn't write %s", path);
    // Silence would leave the user counting on a copy that isn't there.
    if (!s_failing)
      editorSetStatusMessage("Autosave failed: no copy of your changes (see the log)");
    s_failing = 1;
  } else {
    s_failing = 0;
    os_hand_back(path);
    buf->autosaved_dirty = buf->dirty;
  }
  buf->autosave_time = time(NULL);

  gfree(path);
  gfree(tmp);
}

void autosaveDiscard(struct buffer_t *buf) {
  char *path;
  if (!autosaveApplies(buf))
    return;
  path = autosavePath(buf);
  if (path) {
    remove(path);
    gfree(path);
  }
  buf->autosaved_dirty = 0;
  buf->autosave_time = 0;
}

void autosaveTick(void) {
  struct buffer_t *b;
  int first_id;
  const time_t now = time(NULL);
  const int interval = E.constantes.AUTOSAVE_INTERVAL;

  if (interval <= 0 || E.buffers == NULL || now == s_last_scan)
    return;
  s_last_scan = now;

  first_id = E.buffers->buffer_id;
  b = E.buffers;
  do {
    // dirty counts edits since the last save: a value different from the
    // one last autosaved means there is something new to copy.
    if (autosaveApplies(b) && b->dirty && b->dirty != b->autosaved_dirty &&
        now - b->autosave_time >= interval)
      autosaveWrite(b);
    b = b->next;
  } while (b->buffer_id != first_id);
}

/**
 * @brief Puts a copy the user neither recovered nor discarded aside, where
 * the next autosave of the file can't overwrite it.
 */
static void autosaveKeep(const struct buffer_t *buf, const char *path,
                         const time_t mtime) {
  char *home = os_home_dir();
  char *name = (char *)utf8ToString(buf->filename);
  char *full = (char *)utf8ToString(buf->fullname);
  char *kept = NULL;

  if (home && name && full)
    kept = utilFormat("%s/.narval/autosave/kept-%lld-%08llx-%s", home,
                      (long long)mtime, autosaveHash(full) & 0xffffffffULL,
                      autosaveTail(name, 100));
  if (kept && rename(path, kept) == 0) {
    logInfo("[autosave] unrecovered changes kept in %s", kept);
    editorSetStatusMessage("Not recovered - copy kept in %s", kept);
  } else {
    editorSetStatusMessage("Not recovered");
  }
  gfree(home);
  gfree(name);
  gfree(full);
  gfree(kept);
}

void autosaveOfferRecovery(struct buffer_t *buf) {
  char *path;
  char *name;
  char *c;
  char when[32];
  char prompt[512];
  OsFileInfo saved_info;
  OsFileInfo file_info;
  char *file_str;
  int file_exists;
  time_t t;
  struct tm *tm;
  Utf8Char *answer;
  Utf8Char *upath;
  int yes;
  int no;

  if (!autosaveApplies(buf))
    return;
  path = autosavePath(buf);
  if (!path)
    return;
  if (os_file_info(path, &saved_info) != 0) {
    gfree(path);
    return;
  }

  file_str = (char *)utf8ToString(buf->fullname);
  file_exists = file_str && os_file_info(file_str, &file_info) == 0;
  gfree(file_str);
  // Saved after the copy was taken (e.g. by another editor): the copy is
  // stale.
  if (file_exists && file_info.mtime > saved_info.mtime) {
    remove(path);
    gfree(path);
    return;
  }

  t = (time_t)saved_info.mtime;
  tm = localtime(&t);
  if (!tm || strftime(when, sizeof(when), "%Y-%m-%d %H:%M", tm) == 0)
    snprintf(when, sizeof(when), "an earlier session");

  // editorPrompt() takes the question as a format string with one %u for
  // the answer: keep the file name from adding its own %.
  name = (char *)utf8ToString(buf->filename);
  for (c = name; c && *c; c++)
    if (*c == '%')
      *c = '?';
  snprintf(prompt, sizeof(prompt),
           "%s has unsaved changes from %s. Recover them? (y/n): %%u",
           name ? name : "This file", when);
  gfree(name);

  answer = editorPrompt(prompt, NULL, 0);
  yes = answer && answer->length == 1 &&
        (answer->character[0] == 'y' || answer->character[0] == 'Y');
  no = answer && answer->length == 1 &&
       (answer->character[0] == 'n' || answer->character[0] == 'N');
  gfree(answer);

  if (!yes) {
    // Only "n" throws the changes away: ESC or a typo must not.
    if (no) {
      remove(path);
      editorSetStatusMessage("Autosave discarded");
    } else {
      autosaveKeep(buf, path, t);
    }
    gfree(path);
    return;
  }

  upath = stringToUtf8((unsigned char *)path);
  gfree(path);
  if (!upath)
    return;
  editorReloadFrom(buf, upath);
  gfree(upath);
  // Modified until saved: the file on disk is still the old version.
  buf->dirty = 1;
  buf->autosaved_dirty = 1;
  editorSetStatusMessage("Recovered unsaved changes - save to keep them");
}
