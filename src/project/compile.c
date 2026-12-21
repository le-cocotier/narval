/**
 * @file compile.c
 * @brief The build and task runner: a command's output live in *compilation*,
 * its errors as places to jump to.
 * @details One command at a time, started from the platform's shell with its
 * output (stdout and stderr together) on a stream the run loop waits on. Each
 * complete line is cleaned (escape sequences, \r overwrites, tabs, bad UTF-8),
 * shown in a read-only EXPLORER_BUFF and handed to the parser (compile_parse.c),
 * which finds the "file:line:col" in it. A location counts only if the file
 * exists: resolved against the directory make says it is in, then the
 * command's own, then by a unique match among the project's files (go test
 * prints bare names).
 *
 * What bounds it, since the loop handles one key per pass: each poll reads
 * at most COMPILE_POLL_BYTES or COMPILE_POLL_MS; the buffer stops growing at
 * COMPILE_MAX_ROWS (the rest is read, counted and dropped, except the places
 * of errors and warnings, up to COMPILE_PLACE_ROWS more); a row holds at
 * most COMPILE_LINE_MAX bytes; at most COMPILE_MAX_ENTRIES places are kept.
 * A command that ended while a background child still holds its pipe is
 * finished COMPILE_GRACE_MS after its last output.
 *
 * The errors are kept as (file, line) with the file's own row numbers, and
 * move with their lines when text is inserted or removed above them
 * (compileLinesShifted(), from splitScreenLinesShifted()): ENTER on a row
 * of *compilation* lands on the line the compiler meant even after edits.
 */

#include "project/compile.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/define.h"
#include "base/galloc.h"
#include "base/project_files.h"
#include "base/utf8.h"
#include "base/utils.h"
#include "buffer/buffer.h"
#include "builtins/builtins.h"
#include "core/data.h"
#include "core/editor_op.h"
#include "core/file_io.h"
#include "os/os.h"
#include "project/compile_parse.h"
#include "project/project.h"
#include "project/project_search.h"
#include "ui/split_screen.h"

extern EditorConfig E;

#define COMPILE_BUFFER_NAME "*compilation*"
#define COMPILE_PREFIX_NAME "compilation"

#define COMPILE_MAX_ROWS 20000
#define COMPILE_MAX_ENTRIES 5000
#define COMPILE_PLACE_ROWS 1000 // rows past the cap kept for errors and warnings with a place
#define COMPILE_LINE_MAX 2000
#define COMPILE_TEXT_MAX 300
#define COMPILE_POLL_BYTES (128 * 1024)
#define COMPILE_POLL_MS 10
#define COMPILE_GRACE_MS 120
#define COMPILE_MAX_DIRS 16
#define COMPILE_MAX_PROJECT_FILES 200000
#define COMPILE_MAX_SOURCE (4 * 1024 * 1024)

typedef enum {
  TONE_NONE = 0,
  TONE_ERROR,
  TONE_WARNING,
  TONE_NOTE,
  TONE_HEADER,
  TONE_OK,
  TONE_FAIL,
} Tone;

typedef struct {
  char *path;               // canonical, absolute
  int line;                 // 0-based row in the file
  int col;                  // 1-based as the tool printed it; 0: none
  int tab8;                 // gcc's way of counting tabs
  char *raw;                // the source line's start, when tabs or multi-byte characters matter
  int row;                  // row in *compilation*
  CompileSeverity severity;
  char *text;               // the line, for the status bar
} Entry;

// ─── State ──────────────────────────────────────────────────────────────────

static Entry *s_entries = NULL;
static int s_entry_count = 0;
static int s_entry_cap = 0;
static int s_current = -1; // the entry next-error last went to

static unsigned char *s_row_tone = NULL; // per row of *compilation*
static int *s_row_entry = NULL;          // the entry a row holds, or -1
static int s_row_cap = 0;

static int s_buffer_id = -1;

static OsProc *s_proc = NULL;
static int s_running = 0;
static int s_eof = 0;
static int s_exited = 0;
static int s_exit_code = -1;
static int s_killed = 0;
static long long s_start_ms = 0;
static long long s_exit_seen_ms = 0;
static long long s_last_data_ms = 0;

static char s_command[PATH_MAX] = "";
static char s_dir[PATH_MAX] = "";  // where the command ran
static char s_root[PATH_MAX] = ""; // the project it belongs to, for suffix matches

static char *s_partial = NULL; // an incomplete last line
static size_t s_partial_len = 0;
static size_t s_partial_cap = 0;

static int s_errors = 0;
static int s_warnings = 0;
static int s_dropped = 0;
static int s_clang_seen = 0;
static CompileParser s_parser;

static char *s_dirs[COMPILE_MAX_DIRS]; // make's "Entering directory" stack
static int s_dir_count = 0;

static char **s_project_files = NULL; // relative paths, built on the first suffix match
static int s_project_file_count = 0;
static int s_project_file_cap = 0;
static int s_project_files_built = 0;

static char *s_source_path = NULL; // the last source file read for a column
static char *s_source_text = NULL;
static size_t s_source_len = 0;

// ─── Small helpers ──────────────────────────────────────────────────────────

static Buffer *compileBuffer(void) {
  Buffer *buf = bufferFindById(s_buffer_id);
  return buf && buf->type == EXPLORER_BUFF ? buf : NULL;
}

static int isRegularFile(const char *path) {
  OsFileInfo info;
  return os_file_info(path, &info) == 0 && !info.is_dir;
}

// ─── Where files are ────────────────────────────────────────────────────────

static void freeDirStack(void) {
  int i;
  for (i = 0; i < s_dir_count; i++)
    gfree(s_dirs[i]);
  s_dir_count = 0;
}

static void freeProjectFiles(void) {
  int i;
  for (i = 0; i < s_project_file_count; i++)
    gfree(s_project_files[i]);
  gfree(s_project_files);
  s_project_files = NULL;
  s_project_file_count = 0;
  s_project_file_cap = 0;
  s_project_files_built = 0;
}

static int collectProjectFile(const char *rel_path, const char *full_path, void *ctx) {
  char **grown;
  (void)full_path;
  (void)ctx;
  if (s_project_file_count >= COMPILE_MAX_PROJECT_FILES)
    return 1;
  if (s_project_file_count == s_project_file_cap) {
    s_project_file_cap = s_project_file_cap ? s_project_file_cap * 2 : 1024;
    grown = grealloc(s_project_files, (size_t)s_project_file_cap * sizeof(char *));
    if (!grown)
      return 1;
    s_project_files = grown;
  }
  s_project_files[s_project_file_count] = gstrdup(rel_path);
  if (!s_project_files[s_project_file_count])
    return 1;
  s_project_file_count++;
  return 0;
}

// The canonical path of dir/rel when it is an existing file.
static int resolveIn(const char *dir, const char *rel, char *out, const size_t out_size) {
  char joined[PATH_MAX * 2];
  char *real;
  int ok;
  if (dir && *dir)
    snprintf(joined, sizeof(joined), "%s/%s", dir, rel);
  else
    snprintf(joined, sizeof(joined), "%s", rel);
  real = os_realpath(joined);
  if (!real)
    return 0;
  ok = isRegularFile(real) && strlen(real) < out_size;
  if (ok)
    snprintf(out, out_size, "%s", real);
  gfree(real);
  return ok;
}

/**
 * @brief The one file of the project whose path ends with `rel` ("main_test.go",
 * "src/x.c"), or none if there are several.
 */
static int resolveBySuffix(const char *rel, char *out, const size_t out_size) {
  size_t rel_len;
  size_t len;
  int i;
  int found = -1;
  char full[PATH_MAX * 2];

  while (strncmp(rel, "./", 2) == 0)
    rel += 2;
  while (strncmp(rel, "../", 3) == 0)
    rel += 3;
  rel_len = strlen(rel);
  if (rel_len == 0 || !s_root[0])
    return 0;
  if (!s_project_files_built) {
    s_project_files_built = 1;
    projectWalkFiles(s_root, collectProjectFile, NULL);
  }
  for (i = 0; i < s_project_file_count; i++) {
    len = strlen(s_project_files[i]);
    if (len < rel_len || strcmp(s_project_files[i] + len - rel_len, rel) != 0)
      continue;
    if (len > rel_len && s_project_files[i][len - rel_len - 1] != '/')
      continue;
    if (found >= 0)
      return 0; // two files: ambiguous, so no location
    found = i;
  }
  if (found < 0)
    return 0;
  snprintf(full, sizeof(full), "%s/%s", s_root, s_project_files[found]);
  return resolveIn(NULL, full, out, out_size);
}

/**
 * @brief The CompileResolve of the parser: printed path -> the file it names.
 */
static int resolveCallback(const char *printed, const int allow_suffix, char *out,
                           const size_t out_size, void *ctx) {
  char path[PATH_MAX];
  (void)ctx;
  if (!printed[0] || strlen(printed) >= sizeof(path))
    return 0;
  snprintf(path, sizeof(path), "%s", printed);
  os_path_to_slashes(path);
  if (os_path_is_absolute(path))
    return resolveIn(NULL, path, out, out_size);
  if (s_dir_count > 0 && resolveIn(s_dirs[s_dir_count - 1], path, out, out_size))
    return 1;
  if (s_dir[0] && resolveIn(s_dir, path, out, out_size))
    return 1;
  if (allow_suffix && (strchr(path, '.') || strchr(path, '/')))
    return resolveBySuffix(path, out, out_size);
  return 0;
}

static void pushDirectory(const char *dir) {
  char joined[PATH_MAX * 2];
  char *real;
  if (s_dir_count >= COMPILE_MAX_DIRS)
    return;
  if (os_path_is_absolute(dir))
    snprintf(joined, sizeof(joined), "%s", dir);
  else
    snprintf(joined, sizeof(joined), "%s/%s",
             s_dir_count > 0 ? s_dirs[s_dir_count - 1] : s_dir, dir);
  real = os_realpath(joined);
  if (real) {
    s_dirs[s_dir_count++] = gstrdup(real);
    gfree(real);
  }
}

static void popDirectory(void) {
  if (s_dir_count > 0)
    gfree(s_dirs[--s_dir_count]);
}

// ─── The errors ─────────────────────────────────────────────────────────────

static void freeEntries(void) {
  int i;
  for (i = 0; i < s_entry_count; i++) {
    gfree(s_entries[i].path);
    gfree(s_entries[i].raw);
    gfree(s_entries[i].text);
  }
  gfree(s_entries);
  s_entries = NULL;
  s_entry_count = 0;
  s_entry_cap = 0;
  s_current = -1;
}

static void freeSourceCache(void) {
  gfree(s_source_path);
  gfree(s_source_text);
  s_source_path = NULL;
  s_source_text = NULL;
  s_source_len = 0;
}

/**
 * @brief The start of line `line` (1-based) of `path` as it is on disk now,
 * when what is before column `col` holds a tab or a multi-byte character
 * (otherwise column - 1 is the index and nothing need be kept).
 * @details The rows of a buffer have lost their tabs, so the column a tool
 * printed can only be mapped from the file's own text, read here, while the
 * compilation runs and the file is as the compiler saw it. The last file is
 * cached: the errors of a file come together.
 */
static char *readSourcePrefix(const char *path, const int line, const int col) {
  FILE *f;
  long size;
  const char *p;
  const char *end;
  const char *stop;
  int n;
  size_t want;
  size_t i;
  int special = 0;
  char *raw;

  if (col <= 1 || line < 1)
    return NULL;
  if (!s_source_path || strcmp(s_source_path, path) != 0) {
    freeSourceCache();
    f = fopen(path, "rb");
    if (!f)
      return NULL;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0 || size > COMPILE_MAX_SOURCE) {
      fclose(f);
      return NULL;
    }
    s_source_text = galloc((size_t)size + 1);
    if (!s_source_text) {
      fclose(f);
      return NULL;
    }
    s_source_len = fread(s_source_text, 1, (size_t)size, f);
    s_source_text[s_source_len] = '\0';
    fclose(f);
    s_source_path = gstrdup(path);
  }
  p = s_source_text;
  end = s_source_text + s_source_len;
  for (n = 1; n < line && p < end; n++) {
    p = memchr(p, '\n', (size_t)(end - p));
    if (!p)
      return NULL;
    p++;
  }
  if (p >= end)
    return NULL;
  stop = memchr(p, '\n', (size_t)(end - p));
  want = stop ? (size_t)(stop - p) : (size_t)(end - p);
  if (want > (size_t)col * 4 + 4)
    want = (size_t)col * 4 + 4;
  for (i = 0; i < want; i++)
    if (p[i] == '\t' || (unsigned char)p[i] >= 0x80)
      special = 1;
  if (!special)
    return NULL;
  raw = galloc(want + 1);
  if (!raw)
    return NULL;
  memcpy(raw, p, want);
  raw[want] = '\0';
  return raw;
}

static void addEntry(const CompileLine *cl, const int row, const char *text) {
  Entry *grown;
  Entry *e;
  size_t n;
  if (s_entry_count >= COMPILE_MAX_ENTRIES)
    return;
  if (s_entry_count == s_entry_cap) {
    s_entry_cap = s_entry_cap ? s_entry_cap * 2 : 64;
    grown = grealloc(s_entries, (size_t)s_entry_cap * sizeof(Entry));
    if (!grown)
      return;
    s_entries = grown;
  }
  e = &s_entries[s_entry_count];
  memset(e, 0, sizeof(*e));
  e->path = gstrdup(cl->path);
  e->line = cl->line - 1;
  e->col = cl->col;
  e->tab8 = cl->tab8;
  e->row = row;
  e->severity = cl->severity;
  e->raw = readSourcePrefix(cl->path, cl->line, cl->col);
  while (*text == ' ')
    text++;
  n = strlen(text);
  if (n > COMPILE_TEXT_MAX)
    n = COMPILE_TEXT_MAX;
  e->text = galloc(n + 1);
  if (e->text) {
    memcpy(e->text, text, n);
    e->text[n] = '\0';
  }
  if (!e->path) {
    gfree(e->raw);
    gfree(e->text);
    return;
  }
  s_row_entry[row] = s_entry_count;
  s_entry_count++;
}

// ─── Cleaning a line of output ──────────────────────────────────────────────

// The length of the valid UTF-8 character at `s`, or 0.
static int utf8Length(const unsigned char *s) {
  if (s[0] < 0x80)
    return 1;
  if (s[0] >= 0xC2 && s[0] <= 0xDF && (s[1] & 0xC0) == 0x80)
    return 2;
  if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80)
    return 3;
  if (s[0] >= 0xF0 && s[0] <= 0xF4 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 &&
      (s[3] & 0xC0) == 0x80)
    return 4;
  return 0;
}

/**
 * @brief One line as it will show: the part after the last "\r" (a progress
 * line rewriting itself), escape sequences gone, tabs turned into spaces up
 * to the next multiple of 8 (a row never holds a tab), other control bytes
 * dropped, anything that isn't UTF-8 a "?", at most `out_size` - 1 bytes.
 */
static void cleanLine(const unsigned char *in, size_t len, char *out, const size_t out_size) {
  size_t start = 0;
  size_t i;
  size_t o = 0;
  int col = 0;
  int n;
  int k;

  while (len > 0 && in[len - 1] == '\r')
    len--;
  for (i = 0; i + 1 < len; i++)
    if (in[i] == '\r')
      start = i + 1;
  for (i = start; i < len && o + 6 < out_size;) {
    if (in[i] == 0x1b) {
      i++;
      if (i < len && in[i] == '[') { // CSI: up to the final byte
        i++;
        while (i < len && !(in[i] >= 0x40 && in[i] <= 0x7e))
          i++;
        i++;
      } else if (i < len && in[i] == ']') { // OSC: up to BEL or ESC-backslash
        i++;
        while (i < len && in[i] != 0x07 && !(in[i] == 0x1b && i + 1 < len && in[i + 1] == '\\'))
          i++;
        i += (i < len && in[i] == 0x1b) ? 2 : 1;
      } else if (i < len && (in[i] == '(' || in[i] == ')')) {
        i += 2;
      } else {
        i++;
      }
      continue;
    }
    if (in[i] == '\t') {
      n = 8 - col % 8;
      for (k = 0; k < n && o + 6 < out_size; k++) {
        out[o++] = ' ';
        col++;
      }
      i++;
      continue;
    }
    if (in[i] < 0x20 || in[i] == 0x7f) {
      i++;
      continue;
    }
    n = utf8Length(in + i);
    if (n == 0 || i + (size_t)n > len) {
      out[o++] = '?';
      col++;
      i++;
      continue;
    }
    memcpy(out + o, in + i, (size_t)n);
    o += (size_t)n;
    i += (size_t)n;
    col++;
  }
  if (i < len && o + 4 < out_size) { // cut short
    memcpy(out + o, "\xE2\x80\xA6", 3);
    o += 3;
  }
  out[o] = '\0';
}

// ─── *compilation* ──────────────────────────────────────────────────────────

static void clearBufferRows(Buffer *buf) {
  int i;
  for (i = 0; i < buf->numrows; i++)
    bufferFreeRow(&buf->row[i]);
  gfree(buf->row);
  buf->row = NULL;
  buf->numrows = 0;
  buf->x = 0;
  buf->y = 0;
}

static Buffer *ensureBuffer(void) {
  Buffer *buf = compileBuffer();
  Utf8Char *name;
  if (buf)
    return buf;
  name = stringToUtf8((unsigned char *)COMPILE_BUFFER_NAME);
  if (!name)
    return NULL;
  s_buffer_id = bufferCreate(name, READ_ONLY, EXPLORER_BUFF);
  gfree(name);
  buf = compileBuffer();
  if (buf)
    snprintf(buf->focus_prefix, sizeof(buf->focus_prefix), "%s", COMPILE_PREFIX_NAME);
  return buf;
}

static int growRowArrays(const int needed) {
  unsigned char *tone;
  int *entry;
  int cap = s_row_cap ? s_row_cap : 256;
  if (needed <= s_row_cap)
    return 1;
  while (cap < needed)
    cap *= 2;
  tone = grealloc(s_row_tone, (size_t)cap);
  if (!tone)
    return 0;
  s_row_tone = tone;
  entry = grealloc(s_row_entry, (size_t)cap * sizeof(int));
  if (!entry)
    return 0;
  s_row_entry = entry;
  s_row_cap = cap;
  return 1;
}

/**
 * @brief Adds a row at the end of *compilation*.
 * @return the row, or -1 when the buffer is full (the line is dropped).
 */
static int appendRow(Buffer *buf, const char *text, const Tone tone, const int reserve) {
  Utf8Char *u;
  int row = buf->numrows;
  if (row >= COMPILE_MAX_ROWS && !reserve) {
    s_dropped++;
    return -1;
  }
  if (!growRowArrays(row + 1))
    return -1;
  u = stringToUtf8((unsigned char *)text);
  if (!u)
    return -1;
  bufferInsertRow(buf, row, u, utf8StringLen(u) - 1);
  gfree(u);
  s_row_tone[row] = (unsigned char)tone;
  s_row_entry[row] = -1;
  return row;
}

const char *compileRowColor(const Buffer *buf, const int row) {
  if (!buf || buf->buffer_id != s_buffer_id || row < 0 || row >= buf->numrows ||
      row >= s_row_cap)
    return NULL;
  switch ((Tone)s_row_tone[row]) {
  case TONE_ERROR:
  case TONE_FAIL:
    return E.theme.COLOR_REMOVED;
  case TONE_WARNING:
    return E.theme.COLOR_NUMBER;
  case TONE_NOTE:
  case TONE_HEADER:
    return E.theme.COLOR_COMMENT;
  case TONE_OK:
    return E.theme.COLOR_ADDED;
  default:
    return NULL;
  }
}

// ─── Panes ──────────────────────────────────────────────────────────────────

static int paneShowing(const int buffer_id) {
  int i;
  for (i = 0; i < E.layout.num_panes; i++)
    if (E.layout.panes[i].buffer_id == buffer_id)
      return i;
  return -1;
}

static int paneBufferType(const int pane, enum buffer_type *type) {
  Buffer *b = bufferFindById(E.layout.panes[pane].buffer_id);
  if (!b)
    return 0;
  *type = b->type;
  return 1;
}

/**
 * @brief The pane to cut the *compilation* pane out of: the active one if it
 * shows a file, else the tallest that does, else the active one (not
 * *compilation*'s own); -1 when none is tall enough to divide.
 */
static int pickSplitSource(void) {
  int best = -1;
  int i;
  enum buffer_type type;
  const int need = 9; // splitScreenSplitActive(): 2 * 4 rows + the divider
  int active = E.layout.active_pane;

  if (active >= 0 && active < E.layout.num_panes && E.layout.panes[active].buffer_id != s_buffer_id &&
      paneBufferType(active, &type) && type == FILE_BUFF && E.layout.panes[active].height >= need)
    return active;
  for (i = 0; i < E.layout.num_panes; i++) {
    if (E.layout.panes[i].buffer_id == s_buffer_id || E.layout.panes[i].height < need)
      continue;
    if (paneBufferType(i, &type) && type == FILE_BUFF &&
        (best < 0 || E.layout.panes[i].height > E.layout.panes[best].height))
      best = i;
  }
  if (best >= 0)
    return best;
  if (active >= 0 && active < E.layout.num_panes && E.layout.panes[active].buffer_id != s_buffer_id &&
      E.layout.panes[active].height >= need)
    return active;
  for (i = 0; i < E.layout.num_panes; i++)
    if (E.layout.panes[i].buffer_id != s_buffer_id && E.layout.panes[i].height >= need &&
        (best < 0 || E.layout.panes[i].height > E.layout.panes[best].height))
      best = i;
  return best;
}

// Scrolls an unfocused pane showing `buf` so its last row is the bottom one.
static void pinPaneToEnd(EditorPane *pane, Buffer *buf) {
  int last = buf->numrows > 0 ? buf->numrows - 1 : 0;
  pane->saved_buffer_id = buf->buffer_id;
  pane->saved_x = 0;
  pane->saved_y = last;
  pane->y_offset = last - pane->height + 1;
  if (pane->y_offset < 0)
    pane->y_offset = 0;
  pane->x_offset = 0;
  pane->cursor_x = 0;
  pane->cursor_y = last - pane->y_offset;
  pane->shown_buffer_id = pane->buffer_id;
}

/**
 * @brief Keeps every pane whose cursor was on the last row of *compilation*
 * on the new last row.
 * @details editorScroll() only scrolls the pane that has focus: the others
 * keep their cursor in saved_y and are positioned here. A pane whose cursor
 * is anywhere else (the user scrolled back to read) is left alone.
 */
static void followOutput(Buffer *buf, const int old_rows) {
  int i;
  int last = buf->numrows - 1;
  int active_shows = 0;
  EditorPane *pane;
  int saved;

  if (last < 0)
    return;
  for (i = 0; i < E.layout.num_panes; i++) {
    pane = &E.layout.panes[i];
    if (pane->buffer_id != buf->buffer_id)
      continue;
    if (i == E.layout.active_pane) {
      active_shows = 1;
      if (buf->y >= old_rows - 1 || old_rows == 0) {
        buf->y = last;
        buf->x = 0;
      }
      continue;
    }
    saved = pane->saved_buffer_id == buf->buffer_id ? pane->saved_y : old_rows - 1;
    if (saved >= old_rows - 1 || old_rows == 0)
      pinPaneToEnd(pane, buf);
  }
  if (!active_shows && paneShowing(buf->buffer_id) >= 0 && (buf->y >= old_rows - 1 || old_rows == 0)) {
    buf->y = last;
    buf->x = 0;
    buf->cursor_left_x = 0;
    buf->cursor_left_y = last;
  }
}

/**
 * @brief Shows *compilation* in a pane cut off below a file pane, unless a
 * pane already shows it.
 * @param focus 1: the pane takes the focus (CTRL-x C b); 0: the focus stays
 * where it was, as for a build started from the code.
 * @return 1 if the buffer is on screen afterwards.
 */
static int showBuffer(const int focus) {
  Buffer *buf = compileBuffer();
  int idx;
  int src;
  int orig;
  int fresh;
  int total;
  int want;
  EditorPane *pane;
  EditorPane *from;

  if (!buf || E.layout.num_panes == 0)
    return 0;
  idx = paneShowing(s_buffer_id);
  if (idx >= 0) {
    if (focus)
      splitScreenFocusPane(idx);
    return 1;
  }
  src = pickSplitSource();
  if (src < 0) {
    editorSetStatusMessage("No room to show %s: CTRL-x C b shows it in this pane", COMPILE_BUFFER_NAME);
    return 0;
  }
  orig = E.layout.active_pane;
  splitScreenSyncCursor();
  splitScreenFocusPane(src);
  if (splitScreenSplitActive(SPLIT_HORIZONTAL) != 0) {
    splitScreenFocusPane(orig);
    return 0;
  }
  fresh = E.layout.active_pane; // the new pane, last in the array
  from = &E.layout.panes[src];
  pane = &E.layout.panes[fresh];
  // A third of the height for the output, not a half.
  total = from->height + 1 + pane->height;
  want = total / 3;
  if (want < 5)
    want = 5;
  if (want > total - 1 - 4)
    want = total - 1 - 4;
  from->height = total - 1 - want;
  pane->origin_y = from->origin_y + from->height + 1;
  pane->height = want;
  pane->buffer_id = s_buffer_id;
  pane->shown_buffer_id = -1;
  pinPaneToEnd(pane, buf);
  buf->y = buf->numrows > 0 ? buf->numrows - 1 : 0;
  buf->x = 0;
  // The focus goes back to where it was (or, for `focus`, round to the new
  // pane again so its keymap is the one the new buffer wants).
  splitScreenFocusPane(orig == fresh ? src : orig);
  if (focus)
    splitScreenFocusPane(fresh);
  splitScreenSyncTerminalSizes();
  return 1;
}

// ─── Reading the output ─────────────────────────────────────────────────────

static void classifyClang(const char *text) {
  if (strncmp(text, "clang", 5) == 0)
    s_clang_seen = 1;
  else if (isdigit((unsigned char)text[0]) && strstr(text, " generated.") &&
           (strstr(text, "warning") || strstr(text, "error")))
    s_clang_seen = 1;
}

/**
 * @brief One complete line of output: shown, and searched for a location.
 */
static void processLine(Buffer *buf, const unsigned char *raw, const size_t len) {
  char text[COMPILE_LINE_MAX + 8];
  CompileLine cl;
  char dir[PATH_MAX];
  int direction;
  Tone tone = TONE_NONE;
  int row;
  int keep;

  cleanLine(raw, len, text, sizeof(text));
  direction = compileParseDirectory(text, dir, sizeof(dir));
  if (direction > 0)
    pushDirectory(dir);
  else if (direction < 0)
    popDirectory();
  classifyClang(text);

  compileParseLine(&s_parser, text, resolveCallback, NULL, &cl);
  if (cl.severity == COMPILE_SEV_ERROR)
    tone = TONE_ERROR;
  else if (cl.severity == COMPILE_SEV_WARNING)
    tone = TONE_WARNING;
  else if (cl.severity == COMPILE_SEV_NOTE)
    tone = TONE_NOTE;
  if (cl.counted) {
    if (cl.severity == COMPILE_SEV_ERROR)
      s_errors++;
    else
      s_warnings++;
  }
  // Past the row cap the plain output is dropped, but a place to jump to
  // is kept (a long log with its error at the end still has it).
  keep = cl.has_location && cl.severity != COMPILE_SEV_NOTE &&
         buf->numrows < COMPILE_MAX_ROWS + COMPILE_PLACE_ROWS;
  row = appendRow(buf, text, tone, keep);
  if (row >= 0 && cl.has_location)
    addEntry(&cl, row, text);
}

// Feeds bytes: every complete line goes to processLine(), the rest waits.
static void feed(Buffer *buf, const char *data, size_t n) {
  size_t i;
  size_t start = 0;
  char *grown;
  size_t cap;

  for (i = 0; i < n; i++) {
    if (data[i] != '\n')
      continue;
    if (s_partial_len > 0) {
      if (s_partial_len + (i - start) <= COMPILE_LINE_MAX * 4) {
        // join the end of the line to what came before
        cap = s_partial_len + (i - start) + 1;
        if (cap > s_partial_cap) {
          grown = grealloc(s_partial, cap);
          if (!grown)
            return;
          s_partial = grown;
          s_partial_cap = cap;
        }
        memcpy(s_partial + s_partial_len, data + start, i - start);
        s_partial_len += i - start;
      }
      processLine(buf, (const unsigned char *)s_partial, s_partial_len);
      s_partial_len = 0;
    } else {
      processLine(buf, (const unsigned char *)data + start, i - start);
    }
    start = i + 1;
  }
  if (start < n) { // an unfinished line: kept, up to a bound
    if (s_partial_len + (n - start) <= COMPILE_LINE_MAX * 4) {
      cap = s_partial_len + (n - start) + 1;
      if (cap > s_partial_cap) {
        grown = grealloc(s_partial, cap);
        if (!grown)
          return;
        s_partial = grown;
        s_partial_cap = cap;
      }
      memcpy(s_partial + s_partial_len, data + start, n - start);
      s_partial_len += n - start;
    }
  }
}

// ─── The command ────────────────────────────────────────────────────────────

static void stopProcess(void) {
  if (s_proc) {
    os_proc_kill(s_proc);
    os_proc_free(s_proc);
    s_proc = NULL;
  }
  s_running = 0;
}

static void resetRun(void) {
  freeEntries();
  freeDirStack();
  freeProjectFiles();
  freeSourceCache();
  s_errors = 0;
  s_warnings = 0;
  s_dropped = 0;
  s_clang_seen = 0;
  s_partial_len = 0;
  s_killed = 0;
  s_eof = 0;
  s_exited = 0;
  s_exit_code = -1;
  compileParserInit(&s_parser);
}

static void countText(char *out, const size_t size, const int n, const char *noun) {
  snprintf(out, size, "%d %s%s", n, noun, n == 1 ? "" : "s");
}

/**
 * @brief The command has ended and its output is all read: the last line,
 * the status message, the "compilation-finished" hook.
 * @details The running state is cleared first: a hook may start another build.
 */
static void finishRun(Buffer *buf) {
  char line[256];
  char errors[32];
  char warnings[32];
  char command[PATH_MAX];
  char what[64];
  Tone tone;
  double seconds = (double)(os_monotonic_ms() - s_start_ms) / 1000.0;
  int code = s_exit_code;
  int n_errors = s_errors;
  int n_warnings = s_warnings;
  int old_rows = buf->numrows;
  Lisp args;

  if (s_partial_len > 0) {
    processLine(buf, (const unsigned char *)s_partial, s_partial_len);
    s_partial_len = 0;
  }
  if (s_killed)
    code = -1;
  snprintf(command, sizeof(command), "%s", s_command);

  countText(errors, sizeof(errors), n_errors, "error");
  countText(warnings, sizeof(warnings), n_warnings, "warning");
  if (s_killed) {
    snprintf(what, sizeof(what), "killed");
    tone = TONE_FAIL;
  } else if (code == 0) {
    snprintf(what, sizeof(what), "finished (exit 0)");
    tone = TONE_OK;
  } else {
    snprintf(what, sizeof(what), "FAILED (exit %d)", code);
    tone = TONE_FAIL;
  }
  if (s_dropped > 0) {
    snprintf(line, sizeof(line),
             "[%d more lines not shown: *compilation* keeps %d rows, then only errors and warnings]",
             s_dropped, COMPILE_MAX_ROWS);
    appendRow(buf, line, TONE_HEADER, 1);
  }
  appendRow(buf, "", TONE_NONE, 1);
  snprintf(line, sizeof(line), "Compilation %s: %s, %s in %.1fs", what, errors, warnings, seconds);
  appendRow(buf, line, tone, 1);
  buf->dirty = 0;
  followOutput(buf, old_rows);
  editorSetStatusMessage("%s", line);

  stopProcess();
  args = lisp_cons(
      lisp_make_string2(command, E.ctx),
      lisp_cons(lisp_make_int(code),
                lisp_cons(lisp_make_int(n_errors),
                          lisp_cons(lisp_make_int(n_warnings), lisp_null(), E.ctx), E.ctx),
                E.ctx),
      E.ctx);
  runHooks("compilation-finished", args);
}

int compileStreams(OsStream **streams, const int max) {
  if (s_running && !s_eof && s_proc && max > 0) {
    streams[0] = os_proc_output(s_proc);
    return 1;
  }
  return 0;
}

void compilePoll(void) {
  Buffer *buf;
  char chunk[4096];
  long n = 0;
  long long now;
  long long begin;
  size_t total = 0;
  int old_rows;
  int code;
  int drained = 0;

  if (!s_running || !s_proc)
    return;
  buf = compileBuffer();
  if (!buf) { // *compilation* was killed: so is what fed it
    stopProcess();
    return;
  }
  old_rows = buf->numrows;
  begin = os_monotonic_ms();
  if (!s_eof) {
    for (;;) {
      n = os_stream_read(os_proc_output(s_proc), chunk, sizeof(chunk), 0);
      if (n > 0) {
        feed(buf, chunk, (size_t)n);
        total += (size_t)n;
        s_last_data_ms = os_monotonic_ms();
        if (total >= COMPILE_POLL_BYTES || s_last_data_ms - begin >= COMPILE_POLL_MS)
          break; // the rest at the next pass: keys come first
        continue;
      }
      if (n < 0)
        s_eof = 1;
      drained = 1;
      break;
    }
  } else {
    drained = 1;
  }
  if (buf->numrows != old_rows) {
    buf->dirty = 0;
    followOutput(buf, old_rows);
  }

  now = os_monotonic_ms();
  if (!s_exited && os_proc_wait(s_proc, 0, &code)) {
    s_exited = 1;
    s_exit_code = code;
    s_exit_seen_ms = now;
  }
  // Ended, and nothing more is coming: the pipe reached its end, or a
  // child the command left behind still holds it open and has been quiet
  // for a moment.
  if (s_exited && (s_eof || (drained && now - (s_exit_seen_ms > s_last_data_ms ? s_exit_seen_ms
                                                                                : s_last_data_ms) >=
                                            COMPILE_GRACE_MS)))
    finishRun(buf);
}

int compileRun(const char *command, const char *dir) {
  char cmd[PATH_MAX];
  char base[PATH_MAX * 2];
  char *root;
  char *real = NULL;
  char **argv;
  OsSpawn spawn;
  Buffer *buf;
  char text[COMPILE_LINE_MAX + 8];
  char shown[PATH_MAX + 8];
  size_t i;
  int j;
  EditorPane *pane;

  if (!command || !*command || strlen(command) >= sizeof(cmd))
    return 0;
  snprintf(cmd, sizeof(cmd), "%s", command);
  root = projectRootOrCwd();
  if (dir && *dir) {
    if (os_path_is_absolute(dir) || !root)
      snprintf(base, sizeof(base), "%s", dir);
    else
      snprintf(base, sizeof(base), "%s/%s", root, dir);
    real = os_realpath(base);
  } else if (root) {
    real = os_realpath(root);
  } else {
    real = os_getcwd();
  }
  if (!real) {
    editorSetStatusMessage("Compile: no such directory: %s", dir && *dir ? dir : "(project root)");
    gfree(root);
    return 0;
  }

  buf = ensureBuffer();
  if (!buf) {
    gfree(real);
    gfree(root);
    return 0;
  }
  stopProcess(); // "starting again replaces the running command"

  argv = os_shell_argv(cmd);
  memset(&spawn, 0, sizeof(spawn));
  spawn.argv = (const char *const *)argv;
  spawn.cwd = real;
  spawn.stderr_mode = OS_STDERR_MERGE;
  spawn.no_prompt = 1; // no terminal to prompt on: a prompt fails and says so
  s_proc = argv ? os_proc_spawn(&spawn) : NULL;
  os_free_argv(argv);
  if (!s_proc) {
    editorSetStatusMessage("Compile: couldn't start %s", cmd);
    gfree(real);
    gfree(root);
    return 0;
  }

  resetRun();
  snprintf(s_command, sizeof(s_command), "%s", cmd);
  snprintf(s_dir, sizeof(s_dir), "%s", real);
  snprintf(s_root, sizeof(s_root), "%s", root ? root : real);
  gfree(real);
  gfree(root);

  // A fresh *compilation*: the panes showing it start over from the top.
  clearBufferRows(buf);
  for (j = 0; j < E.layout.num_panes; j++) {
    pane = &E.layout.panes[j];
    if (pane->buffer_id != buf->buffer_id)
      continue;
    pane->y_offset = 0;
    pane->x_offset = 0;
    pane->cursor_x = 0;
    pane->cursor_y = 0;
    pane->saved_buffer_id = -1;
  }
  snprintf(shown, sizeof(shown), "$ %s", s_command);
  for (i = 0; shown[i]; i++)
    if (shown[i] == '\n' || shown[i] == '\r')
      shown[i] = ' ';
  cleanLine((const unsigned char *)shown, strlen(shown), text, sizeof(text));
  appendRow(buf, text, TONE_HEADER, 1);
  snprintf(shown, sizeof(shown), "in %s", s_dir);
  cleanLine((const unsigned char *)shown, strlen(shown), text, sizeof(text));
  appendRow(buf, text, TONE_HEADER, 1);
  appendRow(buf, "", TONE_NONE, 1);
  buf->dirty = 0;
  buf->y = buf->numrows - 1;
  buf->x = 0;

  s_start_ms = os_monotonic_ms();
  s_last_data_ms = s_start_ms;
  s_running = 1;
  showBuffer(0);
  editorSetStatusMessage("Running: %s", s_command);
  return 1;
}

static int killRunning(void) {
  if (!s_running || !s_proc)
    return 0;
  s_killed = 1;
  os_proc_kill(s_proc);
  // The exit and the end of the pipe arrive on the next passes of the loop.
  return 1;
}

// ─── Going to an error ──────────────────────────────────────────────────────

static int findOpenFileBuffer(const char *path) {
  int first;
  Buffer *b;
  char *full;
  int same;
  if (E.buffers == NULL)
    return -1;
  first = E.buffers->buffer_id;
  b = E.buffers;
  do {
    if (b->type == FILE_BUFF && b->fullname) {
      full = (char *)utf8ToString(b->fullname);
      same = full && os_path_equal(full, path);
      gfree(full);
      if (same)
        return b->buffer_id;
    }
    b = b->next;
  } while (b->buffer_id != first);
  return -1;
}

// A pane showing a file: the active one, else the next that does.
static int filePane(void) {
  int step;
  int i;
  enum buffer_type type;
  for (step = 0; step < E.layout.num_panes; step++) {
    i = (E.layout.active_pane + step) % E.layout.num_panes;
    if (E.layout.panes[i].buffer_id != s_buffer_id && paneBufferType(i, &type) && type == FILE_BUFF)
      return i;
  }
  return -1;
}

// The cursor of *compilation*, in whichever pane shows it, goes to `row`.
static void placeCompileCursor(const int row) {
  Buffer *cb = compileBuffer();
  int idx = paneShowing(s_buffer_id);
  EditorPane *p;
  if (!cb || idx < 0 || row < 0 || row >= cb->numrows)
    return;
  p = &E.layout.panes[idx];
  cb->y = row;
  cb->x = 0;
  if (idx == E.layout.active_pane)
    return; // editorScroll() follows the focused pane's cursor
  p->saved_buffer_id = cb->buffer_id;
  p->saved_x = 0;
  p->saved_y = row;
  cb->cursor_left_x = 0;
  cb->cursor_left_y = row;
  if (row < p->y_offset || row >= p->y_offset + p->height) {
    p->y_offset = row - p->height / 2;
    if (p->y_offset < 0)
      p->y_offset = 0;
  }
  p->cursor_x = 0;
  p->cursor_y = row - p->y_offset;
  p->x_offset = 0;
  p->shown_buffer_id = p->buffer_id;
}

static int jumpTo(const int idx, const int keep_focus, const int wrapped) {
  Entry *e;
  int orig;
  int pane_idx = -1;
  int existing;
  int id;
  int i;
  int line;
  int x;
  int tab_length;
  int was_compile;
  Buffer *target;
  Buffer *shown;
  EditorPane *pane;
  char status[COMPILE_TEXT_MAX + 64];

  if (idx < 0 || idx >= s_entry_count)
    return 0;
  e = &s_entries[idx];
  if (!isRegularFile(e->path)) {
    editorSetStatusMessage("%s is gone", e->path);
    return 0;
  }
  orig = E.layout.active_pane;
  was_compile = E.layout.panes[orig].buffer_id == s_buffer_id;
  splitScreenSyncCursor();

  existing = findOpenFileBuffer(e->path);
  if (existing != -1)
    for (i = 0; i < E.layout.num_panes && pane_idx < 0; i++)
      if (E.layout.panes[(orig + i) % E.layout.num_panes].buffer_id == existing)
        pane_idx = (orig + i) % E.layout.num_panes;
  if (pane_idx < 0)
    pane_idx = filePane();
  if (pane_idx < 0) { // only *compilation* (or a dashboard) on screen: cut a pane for the file
    if (splitScreenSplitActive(SPLIT_HORIZONTAL) == 0)
      pane_idx = E.layout.active_pane;
    else
      pane_idx = orig;
  }
  splitScreenFocusPane(pane_idx);

  if (existing != -1) {
    bufferSwitch(existing);
  } else {
    id = projectSearchOpenFile(e->path);
    if (id < 0) {
      editorSetStatusMessage("Could not open %s", e->path);
      splitScreenFocusPane(orig);
      return 0;
    }
    bufferSwitch(id);
  }
  pane = &E.layout.panes[E.layout.active_pane];
  target = bufferFindById(pane->buffer_id);
  if (!target)
    return 0;

  line = e->line;
  if (line >= target->numrows)
    line = target->numrows > 0 ? target->numrows - 1 : 0;
  if (line < 0)
    line = 0;
  tab_length = E.constantes.TAB_LENGTH > 0 ? E.constantes.TAB_LENGTH : 4;
  x = e->col > 0 ? compileColumnToIndex(e->raw, e->col, e->tab8 && !s_clang_seen, s_clang_seen,
                                        tab_length)
                 : 0;
  if (target->numrows > 0 && x > target->row[line].size)
    x = target->row[line].size;
  target->y = line;
  target->x = x;
  pane->shown_buffer_id = -1; // the view is fitted around the cursor again
  splitScreenSyncCursor();

  s_current = idx;
  snprintf(status, sizeof(status), "[%d/%d]%s %s", idx + 1, s_entry_count,
           wrapped ? " (wrapped)" : "", e->text ? e->text : "");
  if (keep_focus && was_compile) {
    // Still looking at the output: the file is shown in its pane, the
    // focus goes back.
    for (i = 0; i < E.layout.num_panes; i++)
      if (E.layout.panes[i].buffer_id == s_buffer_id) {
        splitScreenFocusPane(i);
        break;
      }
    splitScreenSyncCursor();
  }
  shown = compileBuffer();
  if (shown)
    placeCompileCursor(e->row);
  editorSetStatusMessage("%s", status);
  return 1;
}

static int stepError(const int direction) {
  int n = s_entry_count;
  int idx = s_current;
  int k;
  int serious = 0;
  int wrapped = 0;
  int active_is_compile;

  if (n == 0) {
    editorSetStatusMessage(s_buffer_id >= 0 && compileBuffer() ? "No errors in %s" : "No compilation yet: CTRL-x C c",
                           COMPILE_BUFFER_NAME);
    return 0;
  }
  for (k = 0; k < n; k++)
    if (s_entries[k].severity != COMPILE_SEV_NOTE)
      serious = 1;
  if (idx < 0)
    idx = direction > 0 ? -1 : 0;
  for (k = 0; k < n; k++) {
    idx += direction;
    if (idx >= n) {
      idx = 0;
      wrapped = 1;
    } else if (idx < 0) {
      idx = n - 1;
      wrapped = 1;
    }
    if (!serious || s_entries[idx].severity != COMPILE_SEV_NOTE)
      break;
  }
  active_is_compile = E.layout.panes[E.layout.active_pane].buffer_id == s_buffer_id;
  return jumpTo(idx, active_is_compile, wrapped);
}

// The place a row of *compilation* stands for: its own, or that of the
// error above it (gcc's source line and caret belong to it).
static int entryForRow(const int row) {
  int r;
  if (!s_row_entry)
    return -1;
  for (r = row; r >= 0 && r > row - 5 && r < s_row_cap; r--)
    if (s_row_entry[r] >= 0)
      return s_row_entry[r];
  return -1;
}

// ─── Saving, killing the pane ───────────────────────────────────────────────

/**
 * @brief Saves the modified files of the project (under `root`): the
 * compiler reads them from disk.
 * @return how many were saved.
 */
static int saveProjectBuffers(const char *root) {
  int ids[256];
  int n = 0;
  int saved = 0;
  int i;
  int first;
  Buffer *b;
  char *path;
  int under;

  if (E.buffers == NULL)
    return 0;
  first = E.buffers->buffer_id;
  b = E.buffers;
  do {
    if (b->type == FILE_BUFF && b->dirty && b->state != READ_ONLY && b->filename && b->fullname &&
        n < 256) {
      path = (char *)utf8ToString(b->fullname);
      under = path && (!root || !*root || utilPathIsUnder(path, root));
      gfree(path);
      if (under)
        ids[n++] = b->buffer_id;
    }
    b = b->next;
  } while (b->buffer_id != first);

  for (i = 0; i < n; i++) {
    b = bufferFindById(ids[i]); // a hook may have killed it
    if (!b)
      continue;
    editorSaveBuffer(b);
    b = bufferFindById(ids[i]);
    if (b && !b->dirty)
      saved++;
  }
  return saved;
}

static int closePane(void) {
  int idx = paneShowing(s_buffer_id);
  Buffer *b;
  int first;
  if (idx < 0) {
    editorSetStatusMessage("%s is not shown", COMPILE_BUFFER_NAME);
    return 0;
  }
  if (E.layout.num_panes > 1)
    return splitScreenClosePane(idx) == 0;
  // The only pane: show another buffer in it, *compilation* stays for later.
  first = s_buffer_id;
  for (b = bufferFindById(first)->next; b && b->buffer_id != first; b = b->next)
    if (b->type == FILE_BUFF) {
      bufferSwitch(b->buffer_id);
      return 1;
    }
  editorSetStatusMessage("No other buffer to show");
  return 0;
}

// ─── Lines moved ────────────────────────────────────────────────────────────

void compileLinesShifted(const Buffer *buf, const int at, const int delta) {
  char *path;
  int i;
  int count;
  Entry *e;

  if (s_entry_count == 0 || buf->type != FILE_BUFF || !buf->fullname || delta == 0)
    return;
  path = (char *)utf8ToString(buf->fullname);
  if (!path)
    return;
  for (i = 0; i < s_entry_count; i++) {
    e = &s_entries[i];
    if (!os_path_equal(e->path, path))
      continue;
    if (delta > 0) {
      if (e->line >= at)
        e->line += delta;
    } else {
      count = -delta;
      if (e->line < at)
        continue;
      // The rows [at, at + count) went: what was on them is where the text joined.
      e->line = e->line < at + count ? (at > 0 ? at - 1 : 0) : e->line - count;
    }
  }
  gfree(path);
}

// ─── Lisp ───────────────────────────────────────────────────────────────────

static int stringArg(Lisp args, const int n, const char **out) {
  int i;
  for (i = 0; i < n && lisp_is_pair(args); i++)
    args = lisp_cdr(args);
  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING)
    return 0;
  *out = lisp_string(lisp_car(args));
  return 1;
}

/** @brief (compile-run "command" ["directory"]) — #t if it started. */
static Lisp l_compileRun(Lisp args, LispError *e, LispContext ctx) {
  const char *command;
  const char *dir = NULL;
  (void)ctx;
  if (!stringArg(args, 0, &command)) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  stringArg(args, 1, &dir);
  return lisp_make_bool(compileRun(command, dir));
}

/** @brief (compile-kill) — ends the running command; #f if none ran. */
static Lisp l_compileKill(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  if (!killRunning()) {
    editorSetStatusMessage("No compilation running");
    return lisp_make_bool(0);
  }
  editorSetStatusMessage("Killing: %s", s_command);
  return lisp_make_bool(1);
}

static Lisp l_compileRunningP(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_bool(s_running);
}

/** @brief (compile-next-error) / (compile-previous-error) */
static Lisp l_compileNextError(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_bool(stepError(1));
}

static Lisp l_compilePreviousError(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_bool(stepError(-1));
}

/** @brief (compile-goto-error) — the error under the cursor of *compilation*; focus moves to the file. */
static Lisp l_compileGotoError(Lisp args, LispError *e, LispContext ctx) {
  Buffer *buf = compileBuffer();
  int idx;
  (void)args;
  (void)e;
  (void)ctx;
  if (!buf || E.layout.panes[E.layout.active_pane].buffer_id != s_buffer_id) {
    editorSetStatusMessage("Not in %s", COMPILE_BUFFER_NAME);
    return lisp_make_bool(0);
  }
  idx = entryForRow(buf->y);
  if (idx < 0) {
    editorSetStatusMessage("No file and line on this row");
    return lisp_make_bool(0);
  }
  return lisp_make_bool(jumpTo(idx, 0, 0));
}

/** @brief (compile-show-buffer) — shows *compilation* and moves the focus to it. */
static Lisp l_compileShowBuffer(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  if (!compileBuffer()) {
    editorSetStatusMessage("No compilation yet: CTRL-x C c");
    return lisp_make_bool(0);
  }
  return lisp_make_bool(showBuffer(1));
}

/** @brief (compile-close) — closes the pane showing *compilation* (the buffer stays). */
static Lisp l_compileClose(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_bool(closePane());
}

/** @brief (compile-last-command) — the last command run ("" before any). */
static Lisp l_compileLastCommand(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  return lisp_make_string2(s_command, ctx);
}

/** @brief (compile-error-count) — (errors . warnings) of the last run. */
static Lisp l_compileErrorCount(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  return lisp_cons(lisp_make_int(s_errors), lisp_make_int(s_warnings), ctx);
}

/** @brief (compile-save-buffers ["root"]) — saves the modified files under root; how many. */
static Lisp l_compileSaveBuffers(Lisp args, LispError *e, LispContext ctx) {
  const char *root = NULL;
  char copy[PATH_MAX];
  (void)e;
  (void)ctx;
  if (stringArg(args, 0, &root) && strlen(root) < sizeof(copy)) {
    snprintf(copy, sizeof(copy), "%s", root);
    return lisp_make_int(saveProjectBuffers(copy));
  }
  return lisp_make_int(saveProjectBuffers(NULL));
}

/**
 * @brief Defines this file's builtins in the Lisp environment.
 * @details Called by initBuiltins() (init.c).
 */
void compileRegisterBuiltins(void) {
  registerBuiltin("compile-run", l_compileRun);
  registerBuiltin("compile-kill", l_compileKill);
  registerBuiltin("compile-running?", l_compileRunningP);
  registerBuiltin("compile-next-error", l_compileNextError);
  registerBuiltin("compile-previous-error", l_compilePreviousError);
  registerBuiltin("compile-goto-error", l_compileGotoError);
  registerBuiltin("compile-show-buffer", l_compileShowBuffer);
  registerBuiltin("compile-close", l_compileClose);
  registerBuiltin("compile-last-command", l_compileLastCommand);
  registerBuiltin("compile-error-count", l_compileErrorCount);
  registerBuiltin("compile-save-buffers", l_compileSaveBuffers);
}

void compileFree(void) {
  stopProcess();
  freeEntries();
  freeDirStack();
  freeProjectFiles();
  freeSourceCache();
  gfree(s_partial);
  s_partial = NULL;
  s_partial_len = 0;
  s_partial_cap = 0;
  gfree(s_row_tone);
  gfree(s_row_entry);
  s_row_tone = NULL;
  s_row_entry = NULL;
  s_row_cap = 0;
}
