/**
 * @file buffer.c
 * @brief Buffers: creating, switching, closing and saving them; their rows and characters
 * @details A buffer is a file, a terminal or a scratch text held as rows of Utf8Char, kept in a circular list
 * (E.buffers). This file has its life (bufferCreate, bufferSwitch, bufferClose, bufferSave) and the row and
 * character primitives everything else edits through (bufferInsertRow, bufferInsertChar, rowSplitAt, ...).
 * The rest of the module is buffer_undo.c, buffer_edit.c, buffer_find.c, buffer_git.c and buffer_lsp.c;
 * buffer_internal.h declares what they share.
 */

#include "buffer/buffer.h"
#include "buffer/buffer_internal.h"
#include "buffer/snippet.h"
#include "term/ansi_parser.h"
#include "core/autosave.h"
#include "dap/breakpoints.h"
#include "buffer/fold.h"
#include "lsp/completion.h"
#include "lsp/lsp_highlight.h"
#include "base/define.h"
#include "core/editor_op.h"
#include "core/file_io.h"
#include "base/galloc.h"
#include "core/input.h"
#include "os/os.h"
#include "base/project_files.h"
#include "process/pty_session.h"
#include "ui/split_screen.h"
#include "buffer/syntax_highlighter.h"
#include "base/text_rows.h"
#include "base/utils.h"
#include "core/data.h"

#include <stdio.h>
#include <string.h>

/***********************************************************************************************************************
 *
 *                                                 extern definitions
 *
 **********************************************************************************************************************/

extern EditorConfig E;
extern int buffer_id;

/**
 * @brief 1 when the characters of `r` before `col` are only spaces and tabs
 * (none at all included).
 */
static int rowHeadIsBlank(const Row *r, int col) {
  int i;
  for (i = 0; i < col && i < r->size; i++)
    if (r->characters[i].length != 1 ||
        (r->characters[i].character[0] != ' ' &&
         r->characters[i].character[0] != '\t'))
      return 0;
  return 1;
}

/**
 * @brief Splits `row` into two rows at character index `col` — the tail
 * ([col, size)) becomes a new row right after it. Pure row mutation: no
 * cursor movement, no undo recording (callers do both themselves).
 */
void rowSplitAt(struct buffer_t *buf, int row, int col) {
  Row *r = &buf->row[row];
  const int head_blank = rowHeadIsBlank(r, col);
  bufferInsertRow(buf, row + 1, &r->characters[col], r->size - col);
  r = &buf->row[row]; // bufferInsertRow's recalloc may have moved the array
  r->size = col;
  END_OF_STRING(r->characters[r->size]);
  // ENTER before a line's code: its breakpoint goes down with the code.
  if (head_blank)
    breakpointsLineMoved(buf, row, row + 1);
}

/**
 * @brief Merges row `row + 1` into `row` (appending its text) and removes
 * row `row + 1`. Inverse of rowSplitAt() at the same (row, col) where col
 * is `row`'s size just before the join. Pure row mutation, same caveats
 * as rowSplitAt().
 */
void rowJoinNext(struct buffer_t *buf, int row) {
  Row *next = &buf->row[row + 1];
  Row *dest = &buf->row[row];
  int i;
  for (i = 0; i < next->size; ++i)
    bufferRowInsertChar(buf, dest, dest->size, &next->characters[i]);
  gfree(next->characters);
  next->characters = NULL;
  memmove(&buf->row[row + 1], &buf->row[row + 2],
          sizeof(Row) * (buf->numrows - row - 2));
  buf->numrows--;
  breakpointsLinesRemoved(buf, row + 1, 1);
  splitScreenLinesShifted(buf, row + 1, -1);
  foldLinesShifted(buf, row + 1, -1);
  syntaxHighlighterInvalidateAfter(buf, row);
}

/**
 * @brief Inserts one blank row at `at`. Pure row mutation.
 */
void rowInsertBlank(struct buffer_t *buf, int at) {
  Utf8Char end_string;
  END_OF_STRING(end_string);
  bufferInsertRow(buf, at, &end_string, 0);
}

/**
 * @brief Removes the row at `at` entirely. Inverse of rowInsertBlank().
 * Pure row mutation.
 */
void rowRemoveAt(struct buffer_t *buf, int at) {
  bufferFreeRow(&buf->row[at]);
  memmove(&buf->row[at], &buf->row[at + 1],
          sizeof(Row) * (buf->numrows - at - 1));
  buf->numrows--;
  breakpointsLinesRemoved(buf, at, 1);
  splitScreenLinesShifted(buf, at, -1);
  foldLinesShifted(buf, at, -1);
  syntaxHighlighterInvalidateAfter(buf, at - 1);
}

/***********************************************************************************************************************
 *
 *                                                 functions definitions
 *
 **********************************************************************************************************************/

/**
 * @brief Finds a buffer by filename
 * @param filename The filename to search for
 * @return Buffer ID if found, -1 if not found
 */
int bufferFindByFilename(Utf8Char *filename) {
  int first_buffer_id;
  Buffer *buffer;
  if (E.buffers == NULL)
    return -1;
  first_buffer_id = E.buffers->buffer_id;
  buffer = E.buffers;
  do {
    if (buffer->filename != NULL &&
        utf8StringCmp(buffer->filename, filename) == 0) {
      return buffer->buffer_id;
    }
    buffer = buffer->next;
  } while (buffer->buffer_id != first_buffer_id);
  return -1;
}

/**
 * @brief Finds a buffer by ID
 * @param buff_id The buffer ID to find
 * @return Pointer to buffer, NULL if not found
 */
struct buffer_t *bufferFindById(int buff_id) {
  int first_buffer_id;
  Buffer *buffer;
  if (E.buffers == NULL)
    return NULL;
  first_buffer_id = E.buffers->buffer_id;
  buffer = E.buffers;
  do {
    if (buffer->buffer_id == buff_id) {
      return buffer;
    }
    buffer = buffer->next;
  } while (buffer->buffer_id != first_buffer_id);
  return NULL;
}

/**
 * @brief Points a file buffer at `path`: sets its filename (the last part),
 * fullname (the resolved absolute path) and path (the directory).
 * @details "~/" is expanded to the home directory ("~" is only $HOME to a
 * shell; to realpath()/fopen() it's a plain directory name), separators
 * become '/', and a path that doesn't exist yet is kept as given. Used when
 * a file is opened and by Save-as.
 * @return 0, or -1 when out of memory (the buffer is left unchanged).
 */
int bufferSetPath(struct buffer_t *buf, const char *path) {
  char expanded[PATH_MAX + 1];
  char fullname[PATH_MAX + 1];
  char directory[PATH_MAX + 1];
  char *home;
  const char *name;
  char *real;
  Utf8Char *new_filename;
  Utf8Char *new_fullname;
  Utf8Char *new_path;

  home = (path[0] == '~' && (path[1] == '/' || path[1] == '\0')) ? os_home_dir()
                                                                 : NULL;
  if (home)
    snprintf(expanded, sizeof(expanded), "%s%s", home, path + 1);
  else
    snprintf(expanded, sizeof(expanded), "%s", path);
  gfree(home);
  os_path_to_slashes(expanded); // "src\\main.c" given the Windows way

  real = os_realpath(expanded);
  // File doesn't exist yet, or path invalid — fall back to the raw path
  snprintf(fullname, sizeof(fullname), "%s", real ? real : expanded);
  gfree(real);
  utilDirname(fullname, directory, sizeof(directory));
  name = strrchr(expanded, '/');
  name = name ? name + 1 : expanded;

  new_filename = stringToUtf8((unsigned char *)name);
  new_fullname = stringToUtf8((unsigned char *)fullname);
  new_path = stringToUtf8((unsigned char *)directory);
  if (!new_filename || !new_fullname || !new_path) {
    gfree(new_filename);
    gfree(new_fullname);
    gfree(new_path);
    return -1;
  }
  gfree(buf->filename);
  gfree(buf->fullname);
  gfree(buf->path);
  buf->filename = new_filename;
  buf->fullname = new_fullname;
  buf->path = new_path;
  return 0;
}

static int compareDirEntries(const void *a, const void *b) {
  const OsDirEntry *x = a;
  const OsDirEntry *y = b;
  if (x->is_dir != y->is_dir)
    return y->is_dir - x->is_dir; // folders first
  return strcmp(x->name, y->name);
}

/**
 * @brief What opening a folder as if it were a file does instead
 * @details `narval some-folder`, CTRL-x CTRL-f on a folder and the file
 * finder all end in bufferCreate(); reading a folder as text gave an empty
 * buffer named after it that saved to nothing. It shows the folder's
 * entries instead: in the dired package (CTRL-x d) when it is loaded, where
 * ENTER opens the entry under the cursor, else in a read-only listing of
 * names (folders first, with a trailing slash).
 * @return the id of the buffer that shows the folder in the active pane
 */
static int bufferShowDirectory(const char *path) {
  int present = 0;
  int n = 0;
  int i;
  int len;
  int id;
  OsDirEntry *entries;
  LispError error = LISP_ERROR_NONE;
  Lisp open_dir;
  Lisp call;
  Utf8Char *title;
  Utf8Char *line;
  struct buffer_t *buf;
  char *text;
  EditorPane *active;

  open_dir = lisp_env_lookup(lisp_env(E.ctx), lisp_make_symbol("dired-open", E.ctx), &present);
  if (present && lisp_type(open_dir) == LISP_LAMBDA) {
    call = lisp_cons(lisp_make_string2(path, E.ctx), lisp_null(), E.ctx);
    lisp_apply(open_dir, call, &error, E.ctx);
    if (error == LISP_ERROR_NONE)
      return splitScreenGetActivePane()->buffer_id;
    editorSetStatusMessage("dired-open failed: %s", lisp_error_string(error));
  }

  entries = os_list_dir(path, &n);
  if (!entries) {
    editorSetStatusMessage("Error: cannot read the folder %s", path);
    return -1;
  }
  qsort(entries, (size_t)n, sizeof(*entries), compareDirEntries);
  text = utilFormat("%s/", path);
  title = stringToUtf8((unsigned char *)text);
  gfree(text);
  id = bufferCreate(title, READ_ONLY, EXPLORER_BUFF);
  gfree(title);
  buf = id >= 0 ? bufferFindById(id) : NULL;
  if (buf) {
    for (i = 0; i < buf->numrows; i++)
      bufferFreeRow(&buf->row[i]);
    gfree(buf->row);
    buf->row = NULL;
    buf->numrows = 0;
    buf->x = buf->y = 0;
    for (i = 0; i < n; i++) {
      text = utilFormat("%s%s", entries[i].name, entries[i].is_dir ? "/" : "");
      line = stringToUtf8((unsigned char *)text);
      gfree(text);
      len = utf8StringLen(line) - 1; // counts the terminator too
      bufferInsertRow(buf, buf->numrows, line, len);
      gfree(line);
    }
    buf->dirty = 0;
    active = splitScreenGetActivePane();
    active->buffer_id = id;
    bufferSwitch(id);
    E.prefix_state = 0; // not the explorer's keys: nothing here to act on
  }
  os_free_dir(entries, n);
  return id;
}

/**
 * @brief Creates a new buffer for a file or terminal
 * @details Allocates buffer slot, loads file content (file buffers only),
 * saves buffer metadata. If a file buffer for this path is already open,
 * switches to the existing buffer instead.
 * @param path Absolute/relative file path (FILE_BUFF) or plain display name
 * (TERMINAL_BUFF)
 * @param state Read-only / read-write state
 * @param type FILE_BUFF or TERMINAL_BUFF
 * @return Buffer ID on success, -1 on failure
 */
int bufferCreate(const Utf8Char *path, enum bufferStatus_e state,
                 enum buffer_type type) {
  Utf8Char *filename;
  char *string_filename;
  const Utf8Char *last_slash;
  const Utf8Char *name_start;
  unsigned char temp_filename[5] = "term";
  int existing_id;
  struct buffer_t *new_buf;
  char *path_str;
  char *fullname_str;
  Lisp hook_args;
  EditorPane *active;
  OsFileInfo info;
  struct prefix_t prefix;
  struct buffer_t *old_next;
  appDebug("Creating new buffer");

  filename = NULL;
  string_filename = NULL;

  if (type == FILE_BUFF && path) {
    path_str = (char *)utf8ToString(path);
    existing_id = path_str && path_str[0] && os_file_info(path_str, &info) == 0 && info.is_dir;
    if (existing_id) {
      existing_id = bufferShowDirectory(path_str);
      gfree(path_str);
      return existing_id;
    }
    gfree(path_str);
  }

  if (type == FILE_BUFF) {
    last_slash = lastSlashUtf8(path);
    name_start = last_slash ? last_slash + 1 : path;

    filename = (Utf8Char *)gcalloc(utf8StringLen(name_start), sizeof(Utf8Char));
    if (!filename)
      return -1;
    utf8Cpy(filename, name_start);
  } else if (type == TERMINAL_BUFF) { // path is already just a plain name, no
    // "term" (the shell of CTRL-x t), or the name given (a debugged
    // program's, ptySessionSetNextProgram()).
    filename = path ? (Utf8Char *)gcalloc(utf8StringLen(path), sizeof(Utf8Char))
                    : stringToUtf8(temp_filename);
    if (filename && path)
      utf8Cpy(filename, path);
    // splitting needed
    if (!filename)
      return -1;
  } else // EXPLORER_BUFF: `path` IS the buffer's display name directly
         // (e.g. "explorer", "*tree*") — not a real filesystem path, so
         // no slash-splitting either. Distinct names let multiple kinds
         // of scratch buffer (explorer sidebar, tree dump, ...) coexist
         // without bufferFindByFilename() treating them as the same one.
  {
    filename = (Utf8Char *)gcalloc(utf8StringLen(path), sizeof(Utf8Char));
    if (!filename)
      return -1;
    utf8Cpy(filename, path);
  }

  // FILE_BUFF deliberately always creates a fresh, independent buffer —
  // the same file can be open in several buffers at once (each with its
  // own cursor/scroll/dirty state, editorOpen() re-reading the file
  // into its own row array), rather than jumping back to whichever
  // buffer already has it open. TERMINAL_BUFF/EXPLORER_BUFF keep the
  // dedup: reusing the one "term" buffer or a singleton scratch buffer
  // like "*explorer*"/"*tree*" by name is the whole point there.
  if (type != FILE_BUFF) {
    existing_id = bufferFindByFilename(filename);
    if (existing_id != -1) {
      gfree(filename);
      // Always the buffer's id: this used to return bufferSwitch()'s own
      // 0-on-success instead, so reusing a scratch buffer by name
      // (editor-scratch-open) handed Lisp buffer 0 — whatever that was.
      // Only a terminal is switched to here; a scratch buffer is left for
      // the caller to place, same as when it's freshly created below.
      if (type == TERMINAL_BUFF && bufferSwitch(existing_id) != 0)
        return -1;
      return existing_id;
    }
  }

  if (E.number_of_buffer >= 64) {
    editorSetStatusMessage("Error: maximum buffers reached (64)");
    gfree(filename);
    return -1;
  }

  new_buf = gcalloc(1, sizeof(struct buffer_t));
  new_buf->buffer_id = buffer_id++;
  new_buf->type = type;
  new_buf->state = state;
  new_buf->x = 0;
  new_buf->y = 0;
  new_buf->dirty = 0;
  new_buf->b_lsp_open = 0;

  new_buf->filename = gcalloc(utf8StringLen(filename), sizeof(Utf8Char));
  if (!new_buf->filename) {
    gfree(filename);
    return -1;
  }
  utf8Cpy(new_buf->filename, filename);
  gfree(filename); // done with the local copy either way

  E.number_of_buffer++;

  if (type == FILE_BUFF) {
    path_str = (char *)utf8ToString(path);
    bufferSetPath(new_buf, path_str);
    gfree(path_str);

    // bufferMaybeStartLsp() checks itself whether a server is
    // registered for this extension — no need to gate the call here too.
    bufferMaybeStartLsp(new_buf);

    appDebug("opening file");
    editorOpen(new_buf);
    appDebug("buffer opened");
    // Before LSP sync, so the server gets the recovered text.
    autosaveOfferRecovery(new_buf);

    // Only meaningful once the server's already running for an earlier
    // file — needs the text just loaded above, so it can't run any
    // earlier than this.
    bufferMaybeSyncLsp(new_buf);

    // Callers traditionally do `active->buffer_id = bufferCreate(...)`
    // themselves, but only after this function returns — too late for
    // a "buffer-opened" hook. Anything the hook calls that resolves
    // "the current buffer" via the active pane (line-text, cursor-row,
    // editor-move-cursor-*, ...) needs this buffer to already be
    // active, or it silently acts on whatever was open before.
    splitScreenGetActivePane()->buffer_id = new_buf->buffer_id;
    bufferRefreshGitInfo(new_buf);

    fullname_str = (char *)utf8ToString(new_buf->fullname);
    hook_args = lisp_cons(
        lisp_make_string2(fullname_str, E.ctx),
        lisp_cons(lisp_make_int(new_buf->buffer_id), lisp_null(), E.ctx),
        E.ctx);
    runHooks("buffer-opened", hook_args);
    gfree(fullname_str);
  } else if (type == TERMINAL_BUFF) // no real filesystem path — don't touch r
                                    // alpath/dirname
  {
    new_buf->pty = NULL;
    new_buf->path = NULL;
    if (path) {
      new_buf->fullname = gcalloc(utf8StringLen(path), sizeof(Utf8Char));
      if (new_buf->fullname)
        utf8Cpy(new_buf->fullname, path);
    } else {
      new_buf->fullname = stringToUtf8((unsigned char *)"term");
    }

    active = splitScreenGetActivePane();
    if (ptySessionSpawn(new_buf, NULL, active->height, active->width) != 0) {
      editorSetStatusMessage("Error: failed to start shell");
      E.number_of_buffer--; // undo the early increment above — this buffer n
                            // ver came up
      return -1;
    }
    prefix = find_prefix("term");
    E.prefix_state = prefix.prefix_id;
  } else // EXPLORER_BUFF: no real filesystem path, no rows yet — Lisp
         // populates content via editor-scratch-set-lines. Doesn't touch
         // the active pane or prefix state itself; callers that need the
         // sidebar split or "explorer" keybind routing set those up
         // explicitly (see editor-explorer-sidebar-open), since a scratch
         // buffer can also just be opened plainly (e.g. a tree dump).
  {
    new_buf->pty = NULL;
    new_buf->path = NULL;
    new_buf->fullname = NULL;
    new_buf->row = NULL;
    new_buf->numrows = 0;
  }

  // Reuses the already-declared char* rather than overwriting the
  // Utf8Char* `filename` with a byte string: assigning one to the other
  // is a type error that gcc 14 (Debian trixie's default) rejects
  // outright, having promoted -Wincompatible-pointer-types to an error.
  string_filename = (char *)utf8ToString(new_buf->filename);
  editorSetStatusMessage("Opened: %s (buffer %d)", string_filename,
                         new_buf->buffer_id);
  gfree(string_filename);
  if (E.buffers != NULL) {
    // Splice new_buf in right after E.buffers. The node that used to
    // be there (old_next) needs its ->prev fixed up too, or walking
    // backward from it forever finds the node that's no longer
    // actually its predecessor — without this, the very first buffer
    // ever created ends up with a ->prev that permanently points to
    // itself instead of wrapping around to the last one.
    old_next = E.buffers->next;
    new_buf->prev = E.buffers;
    new_buf->next = old_next;
    E.buffers->next = new_buf;
    old_next->prev = new_buf;
    E.buffers = new_buf;
  } else {
    new_buf->next = new_buf;
    new_buf->prev = new_buf;
    E.buffers = new_buf;
  }
  return new_buf->buffer_id;
}

int bufferOpenArgs(const char *cwd, char *const *args, const int n_args, int *ids,
                   const int max_ids, int *n_ids) {
  char path[OS_PATH_MAX];
  Utf8Char *upath;
  struct buffer_t *buf;
  int first = -1;
  int line = 0;
  int made = 0;
  int len;
  int id;
  int i;

  for (i = 0; i < n_args; i++) {
    if (utilParseLineArg(args[i], &line))
      continue;
    if (os_path_is_absolute(args[i]) || !cwd || !cwd[0])
      len = snprintf(path, sizeof(path), "%s", args[i]);
    else
      len = snprintf(path, sizeof(path), "%s/%s", cwd, args[i]);
    if (len < 0 || (size_t)len >= sizeof(path)) {
      line = 0;
      continue;
    }
    upath = stringToUtf8((unsigned char *)path);
    id = bufferCreate(upath, READ_AND_WRITE, FILE_BUFF);
    gfree(upath);
    if (id >= 0) {
      buf = bufferFindById(id);
      if (buf && line > 0 && buf->numrows > 0) {
        buf->y = line - 1 < buf->numrows ? line - 1 : buf->numrows - 1;
        buf->x = 0;
      }
      if (first < 0)
        first = id;
      if (ids && made < max_ids)
        ids[made] = id;
      made++;
    }
    line = 0;
  }
  if (n_ids)
    *n_ids = made < max_ids ? made : max_ids;
  if (first >= 0)
    bufferSwitch(first);
  return first;
}

/**
 * @brief Switches to a specific buffer by ID
 * @details Saves current buffer state, loads target buffer content and state.
 * @param buff_id The buffer ID to switch to
 * @return 0 on success, -1 on failure
 */
int bufferSwitch(int buff_id) {
  struct buffer_t *target = NULL;
  const char *prefix_name;
  struct prefix_t prefix;
  target = bufferFindById(buff_id);
  if (target == NULL) {
    editorSetStatusMessage("Error: buffer not found");
    return -1;
  }
  E.layout.panes[E.layout.active_pane].buffer_id = buff_id;

  // Same focus-prefix routing splitScreenSwitchPane() does, so a buffer
  // that carries its own keymap gets it however you arrive: the buffer
  // switcher and CTRL-x ARROW-RIGHT come through here, not through a
  // pane switch. This also covers re-opening the terminal while its
  // buffer already exists — bufferCreate() dedups to bufferSwitch() and
  // returns before ever reaching the code that sets the "term" prefix.
  prefix_name = NULL;
  if (target->type == TERMINAL_BUFF)
    prefix_name = "term";
  else if (target->type == EXPLORER_BUFF)
    prefix_name = target->focus_prefix[0] ? target->focus_prefix : "explorer";

  if (prefix_name) {
    prefix = find_prefix(prefix_name);
    if (prefix.prefix_id != -1)
      E.prefix_state = prefix.prefix_id;
  } else {
    E.prefix_state = 0; // plain file buffer: never inherit a stale keymap
  }

  editorSetStatusMessage("Switched to: %u (buffer %d)", target->filename,
                         buff_id);
  return 0;
}

/**
 * @brief Asks before killing something that can't be recovered: a file
 * buffer with unsaved changes, or a terminal whose shell is still running.
 * @return 1 to go ahead, 0 if the user declined (or pressed ESC).
 */
static int bufferConfirmKill(struct buffer_t *buf) {
  const char *question = NULL;
  char name[256];
  char *name_str;
  char *c;
  char prompt[512];
  const char *u;
  Utf8Char *answer;
  int yes;
  if (buf->type == FILE_BUFF && buf->dirty)
    question = "Buffer %u modified; kill anyway? (y/n): %u";
  else if (buf->type == TERMINAL_BUFF && os_pty_alive(buf->pty))
    question = "Terminal %u still running; kill it? (y/n): %u";
  if (!question)
    return 1;

  // editorPrompt() takes a single %u for the typed answer; substitute the
  // buffer's name into the question first.
  name_str = (char *)utf8ToString(buf->filename);
  snprintf(name, sizeof(name), "%s", name_str ? name_str : "");
  gfree(name_str);
  for (c = name; *c; c++) // the result is a format string: no stray %
    if (*c == '%')
      *c = '?';
  u = strstr(question, "%u");
  snprintf(prompt, sizeof(prompt), "%.*s%s%s", (int)(u - question), question,
           name, u + 2);

  answer = editorPrompt(prompt, NULL, 0);
  yes = answer && answer->length == 1 &&
        (answer->character[0] == 'y' || answer->character[0] == 'Y');
  gfree(answer);
  if (!yes)
    editorSetStatusMessage("Kill cancelled");
  return yes;
}

/**
 * @brief Kills a buffer: every pane showing it moves to another buffer,
 * then the buffer and everything it owns is freed.
 * @details Follows Emacs' kill-buffer: panes aren't closed, they switch to
 * another buffer (a file buffer if there is one). The exception is the
 * explorer-style sidebar — a two-pane layout where the killed buffer is a
 * scratch buffer next to a real one — which collapses to the other pane
 * rather than leaving a file squeezed into the sidebar's width. Asks first
 * for a modified file or a live terminal (bufferConfirmKill()), refuses to
 * kill the very last buffer (every pane must always show one), closes the
 * document on the language server, and fires the "buffer-killed" hook
 * (name buffer-id) once the buffer is gone so packages holding its id —
 * the explorer's sidebar state, say — can drop it.
 * @param buff_id The buffer ID to kill
 * @return 0 on success, -1 if not found, refused, or cancelled
 */
int bufferClose(int buff_id) {
  struct buffer_t *buf = bufferFindById(buff_id);
  LspClient *lsp;
  int other;
  struct buffer_t *other_buf;
  struct buffer_t *replacement;
  struct buffer_t *b;
  int i;
  DiagnosticList *diags;
  int kept;
  char *short_str;
  char *name_str;
  Lisp hook_args;
  if (buf == NULL) {
    editorSetStatusMessage("Error: buffer not found");
    return -1;
  }
  if (buf->next == buf) {
    editorSetStatusMessage("Can't kill the only buffer");
    return -1;
  }
  if (buf->prompt_holds > 0) {
    editorSetStatusMessage("Another window has a prompt open on this buffer");
    return -1;
  }
  if (!bufferConfirmKill(buf))
    return -1;
  // Confirmed: the unsaved changes are meant to go, copy included.
  autosaveDiscard(buf);

  // Sidebar case: collapse to the other pane instead of refilling this one.
  if (buf->type == EXPLORER_BUFF && E.layout.num_panes == 2) {
    other = E.layout.panes[0].buffer_id == buff_id
                ? E.layout.panes[1].buffer_id
                : E.layout.panes[0].buffer_id;
    other_buf = bufferFindById(other);
    if (other != buff_id && other_buf && other_buf->type != EXPLORER_BUFF)
      splitScreenUnify(); // keeps the first non-EXPLORER_BUFF pane
  }

  // Prefer a real, editable file over the read-only splash screen or a
  // scratch/terminal buffer; fall back to anything else that's left.
  replacement = NULL;
  for (b = buf->next; b != buf && !replacement; b = b->next)
    if (b->type == FILE_BUFF && b->state != READ_ONLY)
      replacement = b;
  for (b = buf->next; b != buf && !replacement; b = b->next)
    if (b->type == FILE_BUFF)
      replacement = b;
  if (!replacement)
    replacement = buf->next;

  for (i = 0; i < E.layout.num_panes; i++) {
    if (E.layout.panes[i].buffer_id != buff_id)
      continue;
    if (i == E.layout.active_pane)
      bufferSwitch(replacement->buffer_id); // also resyncs the key prefix
    else
      E.layout.panes[i].buffer_id = replacement->buffer_id;
  }

  // Language server: close the document unless another buffer still has
  // the same file open, and drop its diagnostics — buffer ids are never
  // reused, so nothing would ever replace them.
  if (buf->b_lsp_open) {
    lsp = lspClientForBuffer(buf);
    if (bufferFindOtherLspOpen(buf) == -1 && lsp && lsp->state == LSP_READY)
      lspDidClose(lsp, buf);
    buf->b_lsp_open = 0;
  }
  diags = &E.lsp_diagnostics;
  kept = 0;
  for (i = 0; i < diags->count; i++)
    if (diags->entries[i].buffer_id != buff_id)
      diags->entries[kept++] = diags->entries[i];
  diags->count = kept;

  if (buf->type == TERMINAL_BUFF)
    ptySessionClose(buf);

  // Short name for the status bar, full path for the hook (same as
  // "buffer-opened" passes).
  short_str = (char *)utf8ToString(buf->filename);
  name_str =
      (char *)utf8ToString(buf->fullname ? buf->fullname : buf->filename);

  // Unlink before freeing, and move the list head off it if needed.
  if (E.buffers == buf)
    E.buffers = buf->next;
  buf->next->prev = buf->prev;
  buf->prev->next = buf->next;
  E.number_of_buffer--;

  bufferFree(buf);

  editorSetStatusMessage("Killed %s", short_str ? short_str : "buffer");
  gfree(short_str);
  hook_args =
      lisp_cons(lisp_make_string2(name_str ? name_str : "", E.ctx),
                lisp_cons(lisp_make_int(buff_id), lisp_null(), E.ctx), E.ctx);
  gfree(name_str);
  runHooks("buffer-killed", hook_args);
  return 0;
}

/**
 * @brief Saves current buffer to disk
 * @return 0 on success, -1 on failure
 */
int bufferSave(void) {
  EditorPane *active = splitScreenGetActivePane();
  if (active->buffer_id == -1) {
    editorSetStatusMessage("Error: no buffer active");
    return -1;
  }

  editorSave();
  return 0;
}

/**
 * @brief Index of `row` within `buffer->row`, or -1 if it isn't one of its
 * rows — -1 makes syntaxHighlighterInvalidateAfter() drop the whole cache,
 * the safe answer when we can't tell which row changed.
 */
static int rowIndexOf(const struct buffer_t *buffer, const Row *row) {
  if (!buffer->row || row < buffer->row || row >= buffer->row + buffer->numrows)
    return -1;
  return (int)(row - buffer->row);
}

void bufferInsertRow(struct buffer_t *buffer, int at, Utf8Char *string,
                     int len) {
  if (!textRowInsert(&buffer->row, &buffer->numrows, at, string, len))
    return;
  if (buffer->type != TERMINAL_BUFF) {
    buffer->dirty++;
    buffer->edit_seq++;
  }
  // Rows appended at the end (a file being read) move nothing.
  if (at < buffer->numrows - 1) {
    breakpointsLinesInserted(buffer, at, 1);
    splitScreenLinesShifted(buffer, at, 1);
    foldLinesShifted(buffer, at, 1);
  }
  syntaxHighlighterInvalidateAfter(buffer, at - 1);
}

/**
 * @brief Makes room for `count` empty rows at `at` with one move of the row
 * array (bufferInsertRow() moves it once per row). Pure row mutation.
 */
static int rowsInsertEmpty(struct buffer_t *buf, int at, int count) {
  Row *tmp;
  int i;
  if (count <= 0)
    return 1;
  if (!buf->row || buf->numrows + count > textRowsCapacity(buf->numrows)) {
    tmp = (Row *)grealloc(
        buf->row, sizeof(Row) * (size_t)textRowsCapacity(buf->numrows + count));
    if (!tmp)
      return 0;
    buf->row = tmp;
  }
  memmove(&buf->row[at + count], &buf->row[at],
          sizeof(Row) * (size_t)(buf->numrows - at));
  for (i = at; i < at + count; i++) {
    buf->row[i].size = 0;
    buf->row[i].attrs = NULL;
    buf->row[i].characters = gcalloc(1, sizeof(Utf8Char));
    END_OF_STRING(buf->row[i].characters[0]);
  }
  buf->numrows += count;
  if (at < buf->numrows - count) {
    breakpointsLinesInserted(buf, at, count);
    splitScreenLinesShifted(buf, at, count);
    foldLinesShifted(buf, at, count);
  }
  return 1;
}

/**
 * @brief Inserts `n` characters into `r` at `at`. Pure row mutation.
 */
static void rowInsertChars(Row *r, int at, const Utf8Char *chars, int n) {
  Utf8Char *grown;
  if (n <= 0)
    return;
  grown = grealloc(r->characters, (size_t)(r->size + n + 1) * sizeof(Utf8Char));
  if (!grown)
    return;
  r->characters = grown;
  memmove(r->characters + at + n, r->characters + at,
          (size_t)(r->size - at) * sizeof(Utf8Char));
  memcpy(r->characters + at, chars, (size_t)n * sizeof(Utf8Char));
  r->size += n;
  END_OF_STRING(r->characters[r->size]);
}

/**
 * @brief Inserts UTF-8 `text` ('\n' between lines) at (row, col) without
 * recording undo, and reports where it ends.
 * @details The rows the text needs are made in one go and filled
 * directly, so a large paste costs about as much as loading the same text
 * from a file.
 */
void textInsertRaw(struct buffer_t *buf, int row, int col,
                          const char *text, int *end_row, int *end_col) {
  const unsigned char *p;
  Utf8Char *chars;
  Utf8Char *tail;
  int tail_len;
  int n;
  int lines;
  int line_start;
  int i;
  int cur;
  Row *r;

  *end_row = row;
  *end_col = col;
  if (!text || !text[0])
    return;
  if (buf->numrows == 0)
    rowInsertBlank(buf, 0);
  if (row >= buf->numrows)
    row = buf->numrows - 1;
  if (col > buf->row[row].size)
    col = buf->row[row].size;

  // Decode once; '\n' stays in the array as a line marker.
  chars = galloc((strlen(text) + 1) * sizeof(Utf8Char));
  if (!chars)
    return;
  n = 0;
  lines = 0;
  for (p = (const unsigned char *)text; *p;) {
    if (*p == '\n') {
      chars[n].character[0] = '\n';
      chars[n].length = 0; // marker, never stored in a row
      n++;
      lines++;
      p++;
    } else {
      p += utf8CreateChar(p, &chars[n++]);
    }
  }

  r = &buf->row[row];
  if (lines == 0) {
    rowInsertChars(r, col, chars, n);
    *end_row = row;
    *end_col = col + n;
    gfree(chars);
    syntaxHighlighterInvalidateAfter(buf, row);
    return;
  }

  // Split off what follows the insertion point; it ends up after the
  // inserted text's last line.
  tail_len = r->size - col;
  tail = galloc((size_t)(tail_len + 1) * sizeof(Utf8Char));
  if (!tail || !rowsInsertEmpty(buf, row + 1, lines)) {
    gfree(tail);
    gfree(chars);
    return;
  }
  r = &buf->row[row];
  memcpy(tail, r->characters + col, (size_t)tail_len * sizeof(Utf8Char));
  r->size = col;
  END_OF_STRING(r->characters[r->size]);
  if (rowHeadIsBlank(r, col))
    breakpointsLineMoved(buf, row, row + lines);

  cur = row;
  line_start = 0;
  for (i = 0; i <= n; i++) {
    if (i == n || chars[i].length == 0) {
      r = &buf->row[cur];
      rowInsertChars(r, r->size, chars + line_start, i - line_start);
      line_start = i + 1;
      if (i < n)
        cur++;
    }
  }
  r = &buf->row[cur];
  *end_row = cur;
  *end_col = r->size;
  rowInsertChars(r, r->size, tail, tail_len);
  gfree(tail);
  gfree(chars);
  syntaxHighlighterInvalidateAfter(buf, row);
}

/**
 * @brief Deletes [start_row:start_col, end_row:end_col) without recording
 * undo and returns the deleted text (caller frees). The range is clamped
 * to the buffer.
 */
char *textDeleteRaw(struct buffer_t *buf, int start_row, int start_col,
                           int end_row, int end_col) {
  char *deleted;
  Row *first;
  Row *last;
  int i;
  int removed;
  if (start_row >= buf->numrows)
    return NULL;
  if (end_row >= buf->numrows) {
    end_row = buf->numrows - 1;
    end_col = buf->row[end_row].size;
  }
  if (start_col > buf->row[start_row].size)
    start_col = buf->row[start_row].size;
  if (end_col > buf->row[end_row].size)
    end_col = buf->row[end_row].size;
  if (end_row < start_row || (end_row == start_row && end_col <= start_col))
    return NULL;

  deleted = bufferGetRegionText(buf, start_row, start_col, end_row, end_col);
  first = &buf->row[start_row];
  if (start_row == end_row) {
    memmove(first->characters + start_col, first->characters + end_col,
            (size_t)(first->size - end_col) * sizeof(Utf8Char));
    first->size -= end_col - start_col;
    END_OF_STRING(first->characters[first->size]);
  } else {
    last = &buf->row[end_row];
    first->size = start_col;
    rowInsertChars(first, start_col, last->characters + end_col,
                   last->size - end_col);
    if (first->size == start_col)
      END_OF_STRING(first->characters[first->size]);
    removed = end_row - start_row;
    for (i = start_row + 1; i <= end_row; i++)
      bufferFreeRow(&buf->row[i]);
    memmove(&buf->row[start_row + 1], &buf->row[end_row + 1],
            sizeof(Row) * (size_t)(buf->numrows - end_row - 1));
    buf->numrows -= removed;
    breakpointsLinesRemoved(buf, start_row + 1, removed);
    splitScreenLinesShifted(buf, start_row + 1, -removed);
    foldLinesShifted(buf, start_row + 1, -removed);
  }
  syntaxHighlighterInvalidateAfter(buf, start_row);
  return deleted;
}

/**
 * @brief What a terminal buffer's rows go through when its parser's changes
 * reach it: the breakpoints, the panes' saved lines and the syntax cache of
 * the rows after a row put in the middle, as bufferInsertRow() does it.
 */
static void termRowInserted(void *owner, int at) {
  struct buffer_t *buffer = owner;
  // Rows appended at the end move nothing.
  if (at < buffer->numrows - 1) {
    breakpointsLinesInserted(buffer, at, 1);
    splitScreenLinesShifted(buffer, at, 1);
    foldLinesShifted(buffer, at, 1);
  }
  syntaxHighlighterInvalidateAfter(buffer, at - 1);
}

void bufferTermScreen(struct buffer_t *buf, TermScreen *screen) {
  screen->rows = &buf->row;
  screen->numrows = &buf->numrows;
  screen->state = &buf->term_state;
  screen->y = &buf->y;
  screen->mark_y = &buf->mark_y;
  screen->row_inserted = termRowInserted;
  screen->owner = buf;
}

/**
 * @brief Frees a buffer and everything it owns — rows, names, undo/redo
 * history, git line status, comment-state cache — once it's unlinked.
 * @details The one place that knows what a buffer owns: bufferClose()
 * (CTRL-x k) and the teardown at exit (bFree_structs()) both use it. They
 * used to keep a list each, and the exit one fell behind, leaving every
 * buffer's undo history, git status and comment cache allocated at exit.
 * Doesn't unlink, close a terminal, or tell the language server — that's
 * bufferClose()'s job.
 */
void bufferFree(struct buffer_t *buf) {
  TermScreen screen;
  int i;
  if (!buf)
    return;
  if (buf->type == TERMINAL_BUFF) {
    bufferTermScreen(buf, &screen);
    ansiParserRelease(&screen);
  }
  for (i = 0; i < buf->numrows; i++)
    bufferFreeRow(&buf->row[i]);
  gfree(buf->row);
  gfree(buf->filename);
  gfree(buf->path);
  gfree(buf->fullname);
  undoListClear(&buf->undo_stack);
  undoListClear(&buf->redo_stack);
  gfree(buf->undo_stack.entries);
  gfree(buf->redo_stack.entries);
  gfree(buf->git_lines);
  foldFree(buf);
  lspFreeSymbols(buf->lsp_symbols, buf->lsp_symbols_count);
  gfree(buf->lsp_scopes);
  lspFreeInlayHints(buf->lsp_hints, buf->lsp_hints_count);
  lspFreeInlayHints(buf->lsp_layout, buf->lsp_layout_count);
  lspHighlightFree(&buf->lsp_hl);
  gfree(buf->comment_state);
  gfree(buf->lsp_sent_text);
  gfree(buf);
}

void bufferFreeRow(Row *row) { textRowFree(row); }

/**
 * \fn editorRowInsertChar(erow *row, int at, int c)
 * \param buffer The buffer `row` belongs to
 * \param row Row to insert into
 * \param at Index of where we want to insert the char
 * \param character The character to insert */

void bufferRowInsertChar(struct buffer_t *buffer, Row *row, int at,
                         Utf8Char *character) {
  Utf8Char *new_chars;
  if (buffer->state == READ_ONLY)
    return;
  if (at < 0 || at > row->size)
    return;

  new_chars = (Utf8Char *)grealloc(
      row->characters,
      (row->size + 2) * sizeof(Utf8Char)); // +1 new char, +1 terminator
  if (!new_chars) {
    return;
  }
  row->characters = new_chars;

  memmove(row->characters + at + 1, row->characters + at,
          (row->size - at) * sizeof(Utf8Char));

  memcpy(row->characters + at, character, sizeof(Utf8Char));
  row->size += 1;

  END_OF_STRING(row->characters[row->size]);
  if (buffer->type != TERMINAL_BUFF) {
    ++buffer->dirty;
    buffer->edit_seq++;
  }
  syntaxHighlighterInvalidateAfter(buffer, rowIndexOf(buffer, row));
}

/**
 * \fn bufferRowDelChar(struct bufferConfig *E, frow *frow, int at)
 * \brief Delete the a char at the chosen position on the given row
 * \param buffer The buffer `row` belongs to
 * \param row Row on operation is made
 * \param at Index of the char to delete
 * \note Pure row mutation — does not touch buffer->x. It used to
 * unconditionally decrement it (assuming every caller was a backspace at
 * the cursor), which made this unusable as a general "delete at column N"
 * primitive for anything else (undo replay, forward-delete, region kill).
 * Callers that want the cursor to follow (like bufferDelChar's backspace
 * path) move it themselves. */
void bufferRowDelChar(struct buffer_t *buffer, Row *row, int at) {
  if (buffer->state == READ_ONLY)
    return;
  if (at < 0 || at >= row->size)
    return;
  memmove(row->characters + at, row->characters + (at + 1),
          (row->size - at - 1) * sizeof(Utf8Char));
  row->size -= 1;
  END_OF_STRING(row->characters[row->size]);
  syntaxHighlighterInvalidateAfter(buffer, rowIndexOf(buffer, row));
}

int bufferUsesTabs(const struct buffer_t *buf) {
  static const char *const names[] = {"Makefile", "makefile", "GNUmakefile"};
  static const char *const endings[] = {".mk", ".go"};
  const Row *row;
  char *path;
  const char *name;
  size_t len;
  size_t i;
  int distance;
  int side;
  int at;
  int uses = 0;

  // The nearest indented line, one above rather than one below.
  for (distance = 0; distance < buf->numrows; distance++)
    for (side = -1; side <= 1; side += 2) {
      at = buf->y + side * distance;
      if (at < 0 || at >= buf->numrows)
        continue;
      row = &buf->row[at];
      // " *" is how a block comment goes on, in tab-indented files too.
      if (row->size > 1 && row->characters[0].character[0] == ' ' &&
          row->characters[1].character[0] == ' ')
        return 0;
      if (row->size > 0 && utf8IsTab(&row->characters[0]))
        return 1;
    }

  // None: the languages where only a tab will do.
  path = buf->filename ? (char *)utf8ToString(buf->filename) : NULL;
  if (!path)
    return 0;
  name = strrchr(path, '/');
  name = name ? name + 1 : path;
  for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    uses |= strcmp(name, names[i]) == 0;
  len = strlen(name);
  for (i = 0; i < sizeof(endings) / sizeof(endings[0]); i++)
    uses |= len > strlen(endings[i]) && strcmp(name + len - strlen(endings[i]), endings[i]) == 0;
  gfree(path);
  return uses;
}

/**
 * @brief Typing in a read-only buffer changes nothing: say why. The start
 * screen is one, so this is the first thing many people try.
 */
static void sayReadOnly(void) {
  editorSetStatusMessage("This buffer is read-only. CTRL-x f opens a file to edit.");
}

void bufferInsertChar(Utf8Char *character) {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = bufferFindById(active->buffer_id);
  Utf8Char end_string;
  int col;
  // A terminal buffer's rows are owned by the ANSI parser (ansi_parser.c),
  // which keeps its own attrs[] array in lockstep with row->size — this
  // generic path has no idea attrs[] even exists, so growing row->size
  // through here leaves it undersized relative to what termRenderRow()
  // later reads. That's reachable whenever E.prefix_state doesn't
  // actually match the focused pane's buffer type (e.g. ESCAPE out of the
  // "term" keymap while still looking at the terminal, or a pane
  // collapse landing on it) and ENTER/typing/etc. run as ordinary edits
  // instead of being forwarded to the PTY — a real heap-buffer-overflow,
  // not just wrong-looking output. Ordinary keystrokes belong to the
  // shell via ptyForwardKey(); nothing here should ever touch the row
  // directly, regardless of which prefix let the call through.
  // A read-only buffer's rows don't take the character either: moving on as
  // if they had left the cursor past the end of the line.
  if (!buf || buf->type == TERMINAL_BUFF)
    return;
  if (buf->state == READ_ONLY) {
    sayReadOnly();
    return;
  }
  snippetReplaceSelection(buf); // typing over a selected snippet placeholder replaces it
  if (buf->y == buf->numrows) {
    END_OF_STRING(end_string);
    bufferInsertRow(buf, buf->numrows, &end_string, 0);
  }
  col = buf->x;
  bufferRowInsertChar(buf, &buf->row[buf->y], col, character);
  undoRecord(buf, UNDO_INSERT_CHAR, buf->y, col, *character);
  buf->x = col + 1;
  buf->b_has_changed = 1;
}

void bufferDelChar(void) {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = bufferFindById(active->buffer_id);
  Row *r;
  int col;
  Utf8Char deleted;
  int target_row;
  int prev_char_count;

  // See bufferInsertChar()'s comments — same reasoning, same risks.
  if (!buf || buf->type == TERMINAL_BUFF)
    return;
  if (buf->state == READ_ONLY) {
    sayReadOnly();
    return;
  }

  // BACKSPACE on a selected snippet placeholder deletes the placeholder.
  if (snippetReplaceSelection(buf))
    return;

  /* Nothing to delete */
  if (buf->numrows == 0)
    return;
  if (buf->x == 0 && buf->y == 0)
    return;

  /* Use row_offset, not col_offset, for row indexing */
  r = &buf->row[buf->y];

  if (buf->x > 0) {
    col = buf->x - 1;
    deleted = r->characters[col];
    bufferRowDelChar(buf, r, col);
    undoRecord(buf, UNDO_DELETE_CHAR, buf->y, col, deleted);
    buf->x = col;
  } else {
    /* Merge current row into the previous one */
    target_row = buf->y - 1;
    prev_char_count = buf->row[target_row].size;
    rowJoinNext(buf, target_row);
    undoRecord(buf, UNDO_JOIN_LINE, target_row, prev_char_count, (Utf8Char){0});

    active->cursor_x = utf8ColumnOf(buf->row[target_row].characters,
                                    buf->row[target_row].size, prev_char_count);
    buf->x = prev_char_count;
    active->cursor_y--;
    buf->y--;
  }
  if (buf->type != TERMINAL_BUFF) {
    buf->dirty++;
    buf->edit_seq++;
  }
}

void bufferInsertNewLine(void) {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = bufferFindById(active->buffer_id);
  int split_row;
  int split_col;

  // Unlike character insert/delete (bufferRowInsertChar/bufferRowDelChar),
  // this one never checked READ_ONLY at all — harmless for a normal
  // read-only file buffer (ENTER isn't a destructive edit to undo), but
  // an EXPLORER_BUFF's rows are meant to be set only by Lisp
  // (editor-scratch-set-lines), never mutated from the keyboard.
  if (!buf)
    return;
  if (buf->state == READ_ONLY) {
    sayReadOnly();
    return;
  }
  // TERMINAL_BUFF is READ_AND_WRITE (the shell writes to it constantly),
  // so the check above doesn't cover it — see bufferInsertChar()'s
  // comment for why splitting a terminal's row here is a real
  // memory-safety bug, not just a display one.
  if (buf->type == TERMINAL_BUFF)
    return;

  if (buf->y >= buf->numrows) {
    /* Cursor is past the last row: just append a blank line */
    rowInsertBlank(buf, buf->numrows);
    undoRecord(buf, UNDO_INSERT_ROW, buf->numrows - 1, 0, (Utf8Char){0});
  } else {
    split_row = buf->y;
    split_col = buf->x;
    rowSplitAt(buf, split_row, split_col);
    undoRecord(buf, UNDO_SPLIT_LINE, split_row, split_col, (Utf8Char){0});
  }
  buf->y++;
  buf->x = 0;
}

char *bufferToText(struct buffer_t *buf) {
  size_t total = 0;
  int i;
  Row *row;
  int j;
  char *text;
  char *p;
  for (i = 0; i < buf->numrows; i++) {
    row = &buf->row[i];
    for (j = 0; j < row->size; j++)
      total += row->characters[j].length;
    total += 1; // '\n'
  }

  text = galloc(total + 1);
  if (!text)
    return NULL;

  p = text;
  for (i = 0; i < buf->numrows; i++) {
    row = &buf->row[i];
    for (j = 0; j < row->size; j++) {
      // Most characters are ASCII: a byte store, not a memcpy call (this
      // runs over the whole file at each LSP sync).
      if (row->characters[j].length == 1) {
        *p++ = (char)row->characters[j].character[0];
        continue;
      }
      memcpy(p, row->characters[j].character, row->characters[j].length);
      p += row->characters[j].length;
    }
    *p++ = '\n';
  }
  *p = '\0';
  return text;
}
