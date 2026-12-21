/**
 * @file session.c
 * @brief A project's session: its open files, cursors and panes, saved and
 * reopened. See session.h for what is kept and when.
 * @details The file is text, one thing per line, a path always last so it
 * may hold spaces:
 *
 *   narval-session 1
 *   root /home/me/project
 *   screen 38 120              rows, columns the panes were laid out for
 *   layout 1 0                 SplitMode, the active pane
 *   file 41 8 /home/me/project/main.c           row, column, path
 *   pane 0 0 0 59 38 41 8 30   file, x, y, width, height, row, column, top row
 *
 * Lines it doesn't know are skipped, so a later version can add some.
 */

#include "project/session.h"
#include "base/debug_log.h"
#include "base/galloc.h"
#include "base/utf8.h"
#include "base/utils.h"
#include "buffer/buffer.h"
#include "builtins/builtins.h"
#include "core/data.h"
#include "core/editor_op.h"
#include "os/os.h"
#include "project/project.h"
#include "ui/split_screen.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern EditorConfig E;

#define SESSION_HEADER "narval-session 1"
#define SESSION_SAVE_SECONDS 5
// A session file is a few KB; more than this isn't one.
#define SESSION_MAX_BYTES (1024 * 1024)
// A restored pane smaller than this, in a much smaller window than the one
// the session was saved in, can't be used: one pane is shown instead.
#define SESSION_MIN_WIDTH 10
#define SESSION_MIN_HEIGHT 2

static int s_auto = 0;           // sessionStart() ran: project-switch follows
static int s_restoring = 0;      // half of the files are open: don't save
static char *s_root = NULL;      // the project whose session is saved
static char *s_last_text = NULL; // what was last written, or read
static time_t s_last_check = 0;

// ─── The file format ────────────────────────────────────────────────────────

/**
 * @brief Reads `n` integers separated by spaces at *p, and moves it past
 * them and the space after. 0, or -1 if there aren't as many.
 */
static int readInts(const char **p, int *out, const int n) {
  char *end;
  long value;
  int i;
  for (i = 0; i < n; i++) {
    value = strtol(*p, &end, 10);
    if (end == *p || (*end != ' ' && *end != '\0') || value < INT_MIN || value > INT_MAX)
      return -1;
    out[i] = (int)value;
    *p = *end ? end + 1 : end;
  }
  return 0;
}

/**
 * @brief Whether every pane is inside the screen it was laid out for.
 */
static int panesFit(const Session *s) {
  const SessionPane *p;
  int i;
  for (i = 0; i < s->pane_count; i++) {
    p = &s->panes[i];
    // Each checked against the screen first, so the sums can't overflow.
    if (p->origin_x < 0 || p->origin_y < 0 || p->width < 1 || p->height < 1 ||
        p->width > s->screen_cols || p->height > s->screen_rows ||
        p->origin_x > s->screen_cols - p->width || p->origin_y > s->screen_rows - p->height)
      return 0;
  }
  return 1;
}

char *sessionFormat(const Session *session) {
  const SessionFile *f;
  const SessionPane *p;
  char *text;
  size_t size = 256 + strlen(session->root);
  size_t len;
  int i;

  for (i = 0; i < session->file_count; i++)
    size += strlen(session->files[i].path) + 40;
  size += (size_t)session->pane_count * 110; // "pane" and 8 ints
  text = galloc(size);
  if (!text)
    return NULL;
  len = (size_t)snprintf(text, size, "%s\nroot %s\nscreen %d %d\nlayout %d %d\n", SESSION_HEADER,
                         session->root, session->screen_rows, session->screen_cols, session->mode,
                         session->active);
  for (i = 0; i < session->file_count; i++) {
    f = &session->files[i];
    len += (size_t)snprintf(text + len, size - len, "file %d %d %s\n", f->row, f->col, f->path);
  }
  for (i = 0; i < session->pane_count; i++) {
    p = &session->panes[i];
    len += (size_t)snprintf(text + len, size - len, "pane %d %d %d %d %d %d %d %d\n", p->file,
                            p->origin_x, p->origin_y, p->width, p->height, p->row, p->col,
                            p->y_offset);
  }
  return text;
}

/**
 * @brief One line of the file (without its end) into `s`, whose arrays have
 * room for the maximum.
 */
static void parseLine(const char *line, Session *s) {
  SessionPane pane;
  int n[8];
  const char *p;
  if (strncmp(line, "root ", 5) == 0 && !s->root) {
    s->root = utilStrdup(line + 5);
  } else if (strncmp(line, "screen ", 7) == 0) {
    p = line + 7;
    if (readInts(&p, n, 2) == 0) {
      s->screen_rows = n[0];
      s->screen_cols = n[1];
    }
  } else if (strncmp(line, "layout ", 7) == 0) {
    p = line + 7;
    if (readInts(&p, n, 2) == 0) {
      s->mode = n[0];
      s->active = n[1];
    }
  } else if (strncmp(line, "file ", 5) == 0 && s->file_count < SESSION_MAX_FILES) {
    p = line + 5;
    // A line that can't be read still counts: panes name files by index.
    if (readInts(&p, n, 2) != 0) {
      n[0] = n[1] = 0;
      p = "";
    }
    s->files[s->file_count].path = utilStrdup(p);
    s->files[s->file_count].row = n[0] > 0 ? n[0] : 0;
    s->files[s->file_count].col = n[1] > 0 ? n[1] : 0;
    if (s->files[s->file_count].path)
      s->file_count++;
  } else if (strncmp(line, "pane ", 5) == 0 && s->pane_count < SESSION_MAX_PANES) {
    p = line + 5;
    if (readInts(&p, n, 8) != 0)
      return;
    pane.file = n[0];
    pane.origin_x = n[1];
    pane.origin_y = n[2];
    pane.width = n[3];
    pane.height = n[4];
    pane.row = n[5] > 0 ? n[5] : 0;
    pane.col = n[6] > 0 ? n[6] : 0;
    pane.y_offset = n[7] > 0 ? n[7] : 0;
    s->panes[s->pane_count++] = pane;
  }
}

int sessionParse(const char *text, Session *session) {
  const char *line = text;
  const char *end;
  char *copy;
  size_t len;
  int first = 1;
  int i;

  memset(session, 0, sizeof(*session));
  session->files = gcalloc(SESSION_MAX_FILES, sizeof(SessionFile));
  session->panes = gcalloc(SESSION_MAX_PANES, sizeof(SessionPane));
  if (!session->files || !session->panes)
    return -1;
  while (*line) {
    end = strchr(line, '\n');
    len = end ? (size_t)(end - line) : strlen(line);
    copy = utilStrndup(line, len > 0 && line[len - 1] == '\r' ? len - 1 : len);
    if (!copy)
      return -1;
    if (first && strcmp(copy, SESSION_HEADER) != 0) {
      gfree(copy);
      return -1;
    }
    if (!first)
      parseLine(copy, session);
    first = 0;
    gfree(copy);
    line += end ? len + 1 : len;
  }
  if (!session->root || !session->root[0])
    return -1;

  if (!panesFit(session))
    session->pane_count = 0;
  for (i = 0; i < session->pane_count; i++)
    if (session->panes[i].file < 0 || session->panes[i].file >= session->file_count)
      session->panes[i].file = -1;
  if (session->active < 0 || session->active >= session->pane_count)
    session->active = 0;
  if (session->mode != SPLIT_VERTICAL && session->mode != SPLIT_HORIZONTAL)
    session->mode = SPLIT_NONE;
  return 0;
}

void sessionFree(Session *session) {
  int i;
  for (i = 0; i < session->file_count; i++)
    gfree(session->files[i].path);
  gfree(session->files);
  gfree(session->panes);
  gfree(session->root);
  memset(session, 0, sizeof(*session));
}

char *sessionFilePath(const char *root) {
  const char *dir = utilNarvalDir();
  const char *name = strrchr(root, '/');
  const char *p;
  unsigned long long hash = 14695981039346656037ULL; // FNV-1a
  if (!dir)
    return NULL;
  name = name ? name + 1 : root;
  for (p = root; *p; p++)
    hash = (hash ^ (unsigned char)*p) * 1099511628211ULL;
  // The name is there for whoever looks in the folder; the hash tells two
  // projects of the same name apart.
  return utilFormat("%s/sessions/%.64s-%016llx.session", dir, name, hash);
}

// ─── Saving ─────────────────────────────────────────────────────────────────

/**
 * @brief The path of `buf`'s file, galloc'd, when it belongs in the session
 * of the project at `root`; NULL otherwise.
 */
static char *sessionBufferPath(const Buffer *buf, const char *root) {
  OsFileInfo info;
  char *path;
  // READ_ONLY: the splash screen.
  if (buf->type != FILE_BUFF || buf->state != READ_AND_WRITE || !buf->fullname ||
      buf->project <= 0 || buf->project > E.number_of_projects ||
      !os_path_equal(E.projects[buf->project - 1].root, root))
    return NULL;
  path = (char *)utf8ToString(buf->fullname);
  // Never saved, or deleted since: there is nothing to reopen.
  if (path && (strpbrk(path, "\r\n") || os_file_info(path, &info) != 0)) {
    gfree(path);
    path = NULL;
  }
  return path;
}

/**
 * @brief What is open now, as the session of the project at `root`.
 * @return 0, or -1 when out of memory (sessionFree() it either way).
 */
static int captureSession(const char *root, Session *s) {
  int ids[SESSION_MAX_FILES];
  const EditorPane *pane;
  const Buffer *buf;
  SessionPane *p;
  char *path;
  int i;
  int j;

  memset(s, 0, sizeof(*s));
  s->root = utilStrdup(root);
  s->files = gcalloc(SESSION_MAX_FILES, sizeof(SessionFile));
  s->panes = gcalloc(SESSION_MAX_PANES, sizeof(SessionPane));
  if (!s->root || !s->files || !s->panes)
    return -1;
  s->screen_rows = E.screenrows;
  s->screen_cols = E.screencols;
  if (!E.buffers)
    return 0;

  // E.buffers is the last one opened, and the one after it the first.
  buf = E.buffers;
  do {
    buf = buf->next;
    path = s->file_count < SESSION_MAX_FILES ? sessionBufferPath(buf, root) : NULL;
    if (path) {
      ids[s->file_count] = buf->buffer_id;
      s->files[s->file_count].path = path;
      s->files[s->file_count].row = buf->y;
      s->files[s->file_count].col = buf->x;
      s->file_count++;
    }
  } while (buf != E.buffers);

  if (E.layout.num_panes > SESSION_MAX_PANES)
    return 0;
  s->mode = E.layout.mode;
  s->active = E.layout.active_pane;
  s->pane_count = E.layout.num_panes;
  for (i = 0; i < s->pane_count; i++) {
    pane = &E.layout.panes[i];
    p = &s->panes[i];
    p->file = -1;
    p->origin_x = pane->origin_x;
    p->origin_y = pane->origin_y;
    p->width = pane->width;
    p->height = pane->height;
    for (j = 0; j < s->file_count; j++)
      if (ids[j] == pane->buffer_id)
        p->file = j;
    if (p->file < 0)
      continue;
    p->row = s->files[p->file].row;
    p->col = s->files[p->file].col;
    p->y_offset = pane->y_offset;
    // The buffer's cursor is the focused pane's; the others keep theirs.
    if (i != s->active && pane->saved_buffer_id == pane->buffer_id) {
      p->row = pane->saved_y;
      p->col = pane->saved_x;
    }
  }
  return 0;
}

/**
 * @brief Writes `text` to `path`, replacing it in one step. 0 or -1.
 */
static int writeSessionFile(const char *path, const char *text) {
  char dir[OS_PATH_MAX];
  char err[256] = "";
  char *tmp = utilFormat("%s.tmp", path);
  FILE *f;
  int ok;

  if (!tmp)
    return -1;
  utilDirname(path, dir, sizeof(dir));
  os_mkdirs(dir, err, sizeof(err));
  os_hand_back(dir);
  f = fopen(tmp, "wb");
  ok = f != NULL && fputs(text, f) >= 0 && os_file_flush(f) == 0;
  if (f && fclose(f) != 0)
    ok = 0;
  ok = ok && os_replace_file(tmp, path, err, sizeof(err)) == 0;
  if (!ok) {
    remove(tmp);
    logWarn("[session] couldn't write %s: %s", path, err);
  } else {
    os_hand_back(path);
  }
  gfree(tmp);
  return ok ? 0 : -1;
}

/**
 * @brief Saves the followed project's session, unless the file already says
 * the same.
 * @return how many files it holds (0: none open, nothing written), or -1.
 */
static int saveSession(void) {
  Session s;
  char *text = NULL;
  char *path = NULL;
  int count = -1;

  if (!s_root || s_restoring)
    return 0;
  if (captureSession(s_root, &s) == 0) {
    count = s.file_count;
    text = count > 0 ? sessionFormat(&s) : NULL;
  }
  if (text && (!s_last_text || strcmp(text, s_last_text) != 0)) {
    path = sessionFilePath(s_root);
    // Remembered even when it can't be written (a full disk): it is tried
    // again once something changes, not every few seconds.
    gfree(s_last_text);
    s_last_text = text;
    if (!path || writeSessionFile(path, text) != 0)
      count = -1;
    text = NULL;
  }
  gfree(text);
  gfree(path);
  sessionFree(&s);
  return count;
}

/**
 * @brief Follows the project at `root` from now on (NULL: none).
 */
static void followProject(const char *root) {
  char *copy = root ? utilStrdup(root) : NULL;
  gfree(s_root);
  s_root = copy;
  gfree(s_last_text);
  s_last_text = NULL;
}

// ─── Restoring ──────────────────────────────────────────────────────────────

/**
 * @brief The text of `path`, galloc'd, or NULL.
 */
static char *readSessionFile(const char *path) {
  OsFileInfo info;
  FILE *f;
  char *text;
  size_t n;
  if (os_file_info(path, &info) != 0 || info.is_dir || info.size > SESSION_MAX_BYTES)
    return NULL;
  f = fopen(path, "rb");
  if (!f)
    return NULL;
  text = galloc((size_t)info.size + 1);
  if (text) {
    n = fread(text, 1, (size_t)info.size, f);
    text[n] = '\0';
  }
  fclose(f);
  return text;
}

/**
 * @brief The session of the project at `root`, as last saved. 0, or -1
 * without one (sessionFree() it either way).
 */
static int loadSession(const char *root, Session *s) {
  char *path = sessionFilePath(root);
  char *text = path ? readSessionFile(path) : NULL;
  int rc = -1;
  memset(s, 0, sizeof(*s));
  if (text) {
    rc = sessionParse(text, s);
    if (rc == 0 && !os_path_equal(s->root, root))
      rc = -1;
    if (rc != 0)
      logWarn("[session] %s can't be read, ignored", path);
  }
  gfree(text);
  gfree(path);
  return rc;
}

/**
 * @brief The file buffer already open on `path`, or NULL.
 */
static Buffer *openBuffer(const char *path) {
  Buffer *b = E.buffers;
  char *name;
  int same;
  if (!b)
    return NULL;
  do {
    if (b->type == FILE_BUFF && b->fullname) {
      name = (char *)utf8ToString(b->fullname);
      same = name && os_path_equal(name, path);
      gfree(name);
      if (same)
        return b;
    }
    b = b->next;
  } while (b != E.buffers);
  return NULL;
}

/**
 * @brief Puts the cursor of `buf` at (row, col), or as near as the file
 * goes now.
 * @details cursor_left_* too: the cursor wasn't moved on purpose since a
 * pane left it, so each pane gets its own back (splitScreenSyncCursor()).
 */
static void placeCursor(Buffer *buf, const int row, const int col) {
  buf->y = row < buf->numrows ? row : (buf->numrows > 0 ? buf->numrows - 1 : 0);
  buf->x = buf->y < buf->numrows ? col : 0;
  if (buf->y < buf->numrows && buf->x > buf->row[buf->y].size)
    buf->x = buf->row[buf->y].size;
  buf->cursor_left_x = buf->x;
  buf->cursor_left_y = buf->y;
  buf->cursor_pane = 0;
}

/**
 * @brief Opens the session's files that still exist; the buffer id of each
 * goes in `ids` (-1: not opened).
 * @return how many are open
 */
static int openFiles(const Session *s, int *ids) {
  OsFileInfo info;
  Utf8Char *path;
  Buffer *buf;
  int count = 0;
  int i;
  for (i = 0; i < s->file_count; i++) {
    ids[i] = -1;
    if (os_file_info(s->files[i].path, &info) != 0 || info.is_dir)
      continue;
    buf = openBuffer(s->files[i].path);
    if (buf) {
      ids[i] = buf->buffer_id;
    } else {
      path = stringToUtf8((unsigned char *)s->files[i].path);
      ids[i] = path ? bufferCreate(path, READ_AND_WRITE, FILE_BUFF) : -1;
      gfree(path);
      buf = bufferFindById(ids[i]);
      if (buf)
        placeCursor(buf, s->files[i].row, s->files[i].col);
    }
    if (buf)
      count++;
  }
  return count;
}

/**
 * @brief Lays the panes out as the session had them, fitted to the screen's
 * size now, each on its buffer (-1 when it can't be shown).
 * @return 0, or -1 (the layout is left as it was)
 */
static int layOutPanes(const Session *s, const int *ids) {
  EditorPane *panes;
  EditorPane *pane;
  const SessionPane *p;
  int i;

  if (s->pane_count == 0)
    return -1;
  panes = gcalloc((size_t)s->pane_count, sizeof(EditorPane));
  if (!panes)
    return -1;
  for (i = 0; i < s->pane_count; i++) {
    p = &s->panes[i];
    pane = &panes[i];
    pane->buffer_id = p->file >= 0 ? ids[p->file] : -1;
    pane->origin_x = p->origin_x;
    pane->origin_y = p->origin_y;
    pane->width = p->width;
    pane->height = p->height;
    pane->saved_x = p->col;
    pane->saved_y = p->row;
    pane->saved_buffer_id = pane->buffer_id;
    pane->y_offset = p->y_offset;
    pane->is_active = i == s->active;
  }
  splitScreenSaveCursor();
  gfree(E.layout.panes);
  E.layout.panes = panes;
  E.layout.num_panes = s->pane_count;
  E.layout.active_pane = s->active;
  E.layout.mode = (SplitMode)s->mode;
  splitScreenResize(s->screen_rows, s->screen_cols);
  return 0;
}

/**
 * @brief Closes the panes that have no buffer; if one can't be, or all of
 * them are in that case, they show `fallback`.
 */
static void closeEmptyPanes(const int fallback) {
  int i;
  for (i = E.layout.num_panes - 1; i >= 0; i--)
    if (E.layout.panes[i].buffer_id == -1 &&
        (E.layout.num_panes < 2 || splitScreenClosePane(i) != 0))
      E.layout.panes[i].buffer_id = fallback;
}

static int panesUsable(void) {
  int i;
  for (i = 0; i < E.layout.num_panes; i++)
    if (E.layout.panes[i].width < SESSION_MIN_WIDTH ||
        E.layout.panes[i].height < SESSION_MIN_HEIGHT)
      return 0;
  return 1;
}

/**
 * @brief Scrolls each pane to where it was, or around its cursor when that
 * is off screen (another window size, a file that changed).
 */
static void scrollPanes(void) {
  EditorPane *pane;
  const Buffer *buf;
  int row;
  int i;
  for (i = 0; i < E.layout.num_panes; i++) {
    pane = &E.layout.panes[i];
    pane->shown_buffer_id = -1; // fitted to the buffer's cursor when drawn
    buf = bufferFindById(pane->buffer_id);
    if (!buf || pane->saved_buffer_id != pane->buffer_id)
      continue;
    row = pane->saved_y < buf->numrows ? pane->saved_y : (buf->numrows > 0 ? buf->numrows - 1 : 0);
    if (row < pane->y_offset || row >= pane->y_offset + pane->height)
      pane->y_offset = row < pane->height ? 0 : row - pane->height / 2;
    pane->cursor_y = row - pane->y_offset;
    pane->shown_buffer_id = pane->buffer_id;
  }
}

/**
 * @brief Reopens the session of the project at `root`.
 * @return how many of its files are open (0: no session, or none of its
 * files exist any more, and the screen is left as it was)
 */
static int restoreSession(const char *root) {
  Session s;
  int ids[SESSION_MAX_FILES];
  const EditorPane *active;
  Buffer *buf;
  int count = 0;
  int last = -1;
  int i;

  if (s_restoring) // from a prompt one of the files opened
    return 0;
  if (loadSession(root, &s) != 0) {
    sessionFree(&s);
    return 0;
  }
  s_restoring = 1;
  count = openFiles(&s, ids);
  for (i = 0; i < s.file_count; i++)
    if (ids[i] != -1)
      last = ids[i];
  if (count > 0) {
    if (layOutPanes(&s, ids) == 0) {
      closeEmptyPanes(last);
      if (!panesUsable())
        splitScreenKeepOnlyActive();
      scrollPanes();
      active = splitScreenGetActivePane();
      buf = bufferFindById(active->buffer_id);
      if (buf && active->saved_buffer_id == active->buffer_id)
        placeCursor(buf, active->saved_y, active->saved_x);
    }
    active = splitScreenGetActivePane();
    // Also gives the keys back to the editor, if a terminal had them.
    bufferSwitch(bufferFindById(active->buffer_id) && s.pane_count ? active->buffer_id : last);
    logInfo("[session] %d of %d files reopened in %s", count, s.file_count, root);
  }
  s_restoring = 0;
  sessionFree(&s);
  return count;
}

static void reportRestored(const int count) {
  editorSetStatusMessage(count == 1 ? "Session restored: %d file" : "Session restored: %d files",
                         count);
}

// ─── session.h ──────────────────────────────────────────────────────────────

int sessionStart(void) {
  const char *root = projectCurrentRoot();
  int count;
  s_auto = 1;
  if (!root || !E.constantes.SESSION_RESTORE)
    return 0;
  followProject(root);
  // s_root, not `root`: opening files may grow the project list.
  count = s_root ? restoreSession(s_root) : 0;
  if (count > 0)
    reportRestored(count);
  return count;
}

int sessionProjectSwitched(void) {
  const char *root = projectCurrentRoot();
  int count;
  if (!s_auto || s_restoring || !root || (s_root && os_path_equal(root, s_root)))
    return 0;
  saveSession();
  followProject(E.constantes.SESSION_RESTORE ? root : NULL);
  count = s_root ? restoreSession(s_root) : 0;
  if (count > 0)
    reportRestored(count);
  return count;
}

void sessionTick(void) {
  const time_t now = time(NULL);
  if (!s_root || s_restoring)
    return;
  if (now >= s_last_check && now - s_last_check < SESSION_SAVE_SECONDS)
    return;
  s_last_check = now;
  saveSession();
}

void sessionStop(void) {
  saveSession();
  followProject(NULL);
  s_auto = 0;
}

/**
 * @brief Makes the current project the followed one, saving the session of
 * the one before. 0, or -1 (and says so) outside any project.
 */
static int followCurrentProject(void) {
  const char *root = projectCurrentRoot();
  if (!root) {
    editorSetStatusMessage("No project here: a session belongs to a project");
    return -1;
  }
  if (!s_root || !os_path_equal(root, s_root)) {
    saveSession();
    followProject(root);
  }
  return s_root ? 0 : -1;
}

/**
 * @brief (session-save) — saves the current project's open files, cursors
 * and panes now, and from then on whenever they change. #t if it could.
 */
static Lisp l_sessionSave(Lisp args, LispError *e, LispContext ctx) {
  int count;
  (void)args;
  (void)e;
  (void)ctx;
  if (s_restoring || followCurrentProject() != 0)
    return lisp_false();
  gfree(s_last_text); // write it even if nothing changed
  s_last_text = NULL;
  count = saveSession();
  if (count > 0)
    editorSetStatusMessage(count == 1 ? "Session saved: %d file" : "Session saved: %d files",
                           count);
  else
    editorSetStatusMessage(count == 0 ? "No file of this project is open: nothing to save"
                                      : "The session couldn't be saved (CTRL-x h l)");
  return lisp_make_bool(count > 0);
}

/**
 * @brief (session-restore) — reopens the current project's session as last
 * saved, in place of the panes shown now; returns how many files it has.
 * Files already open keep their buffer, unsaved changes included.
 */
static Lisp l_sessionRestore(Lisp args, LispError *e, LispContext ctx) {
  int count;
  (void)args;
  (void)e;
  (void)ctx;
  if (s_restoring || followCurrentProject() != 0)
    return lisp_make_int(0);
  count = restoreSession(s_root);
  if (count > 0)
    reportRestored(count);
  else
    editorSetStatusMessage("No saved session for this project");
  return lisp_make_int(count);
}

/**
 * @brief (session-forget) — deletes the current project's saved session,
 * and stops saving it until narval starts again. #t if there was one.
 */
static Lisp l_sessionForget(Lisp args, LispError *e, LispContext ctx) {
  const char *root = projectCurrentRoot();
  char *path = root ? sessionFilePath(root) : NULL;
  int removed;
  (void)args;
  (void)e;
  (void)ctx;
  removed = path && remove(path) == 0;
  gfree(path);
  if (root && s_root && os_path_equal(root, s_root))
    followProject(NULL);
  editorSetStatusMessage(removed ? "Session forgotten" : "No saved session for this project");
  return lisp_make_bool(removed);
}

void sessionRegisterBuiltins(void) {
  registerBuiltin("session-save", l_sessionSave);
  registerBuiltin("session-restore", l_sessionRestore);
  registerBuiltin("session-forget", l_sessionForget);
}
