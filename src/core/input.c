#include "core/input.h"
#include "core/config_load.h"
#include "core/macro.h"
#include "buffer/buffer.h"
#include "buffer/fold.h"
#include "buffer/snippet.h"
#include "builtins/builtins.h"
#include "lsp/completion.h"
#include "lsp/word_completion.h"
#include "core/data.h"
#include "base/define.h"
#include "core/editor_op.h"
#include "base/galloc.h"
#include "core/output.h"
#include "ui/split_screen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui/buffer_switcher.h"
#include "ui/file_finder.h"
#include "ui/list_popup.h"
#include "lsp/lsp_ui.h"
#include "process/pty_session.h"
#include "buffer/syntax_highlighter.h"
#include "core/terminal.h"
#include "base/utf8.h"
#include "os/os.h"

/**
 * @brief The id of the "*" (global) prefix, looked up by name and cached.
 * @details A keybind registered under "*" matches regardless of
 * E.prefix_state (see executeKeyBind()) — it's how e.g. a single CTRL-g
 * binding resets to no-prefix from inside any other prefix. Looked up by
 * name rather than hardcoded: init.c registers "*" as a built-in prefix,
 * but doesn't guarantee it a particular id (unlike "no-prefix", which
 * several other files do hardcode as id 0), so this has to ask
 * find_prefix() instead of assuming an index.
 *
 * find_prefix() itself is unconditionally registered by initEditor()
 * before any config loads, so the "name not found" fallback it has (it
 * returns E.prefix[0], i.e. "no-prefix") is unreachable here in practice
 * — noted because that fallback would otherwise be a real problem: it'd
 * make this return "no-prefix"'s own id, and every "no-prefix" keybind
 * would then match unconditionally, the same as an actual "*" one does.
 */
int starPrefixId(void) {
  static int id = -2; // -2: not yet looked up: distinct from -1 (find_prefix's
                      // own not-found)
  if (id == -2)
    id = find_prefix("*").prefix_id;
  return id;
}

/**
 * @file input.c
 * @brief Input handling module for the Narval text editor
 * @details Manages user input processing, key bindings, cursor movement, and
 * file path completion
 */

/***********************************************************************************************************************
 *
 *                                                 extern definitions
 *
 **********************************************************************************************************************/

extern EditorConfig E;

/***********************************************************************************************************************
 *
 *                                                 functions definitions
 *
 **********************************************************************************************************************/

static int compareNames(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

void fileCompletionFree(FileCompletion *fc) {
  int i;
  for (i = 0; i < fc->count; i++)
    gfree(fc->names[i]);
  gfree(fc->names);
  gfree(fc->dir);
  memset(fc, 0, sizeof(*fc));
}

/**
 * @brief Collects the entries of `path`'s directory that start with its
 * last component
 * @details `path` is split at its last '/': "/a/b/fo" lists "/a/b/" for
 * names starting with "fo"; "/a/b/" lists everything in "/a/b/". Names are
 * sorted, and directories get a trailing '/'. `common` is the length of
 * the prefix all matches share, cut back to a whole UTF-8 character.
 * @param path UTF-8 path to complete (absolute, or relative to the cwd)
 * @param fc filled in; release with fileCompletionFree()
 * @return number of matches (0 if the directory can't be read)
 */
int fileCompletionMatches(const char *path, FileCompletion *fc) {
  OsDirEntry *entries;
  const char *slash = strrchr(path, '/');
  const char *prefix = slash ? slash + 1 : path;
  size_t dir_len = slash ? (size_t)(slash - path) + 1 : 0;
  size_t prefix_len = strlen(prefix);
  size_t name_len;
  size_t n;
  int count = 0;
  int i;
  char *list_dir;

  memset(fc, 0, sizeof(*fc));
  fc->dir = galloc(dir_len + 1);
  if (!fc->dir)
    return 0;
  memcpy(fc->dir, path, dir_len);
  fc->dir[dir_len] = '\0';

  list_dir = dir_len ? fc->dir : ".";
  entries = os_list_dir(list_dir, &count);
  if (!entries)
    return 0;
  fc->names = galloc((size_t)(count ? count : 1) * sizeof(char *));
  if (!fc->names) {
    os_free_dir(entries, count);
    return 0;
  }
  for (i = 0; i < count; i++) {
    if (strncmp(entries[i].name, prefix, prefix_len) != 0)
      continue;
    // Hidden entries only when asked for with a leading '.'
    if (entries[i].name[0] == '.' && prefix[0] != '.')
      continue;
    name_len = strlen(entries[i].name);
    fc->names[fc->count] = galloc(name_len + 2);
    if (!fc->names[fc->count])
      continue;
    memcpy(fc->names[fc->count], entries[i].name, name_len);
    if (entries[i].is_dir)
      fc->names[fc->count][name_len++] = '/';
    fc->names[fc->count][name_len] = '\0';
    fc->count++;
  }
  os_free_dir(entries, count);

  if (fc->count == 0)
    return 0;
  qsort(fc->names, (size_t)fc->count, sizeof(char *), compareNames);

  fc->common = strlen(fc->names[0]);
  for (i = 1; i < fc->count; i++) {
    for (n = 0; n < fc->common && fc->names[i][n] == fc->names[0][n]; n++)
      ;
    fc->common = n;
  }
  // Never stop in the middle of a multi-byte character.
  while (fc->common > 0 &&
         ((unsigned char)fc->names[0][fc->common] & 0xC0) == 0x80)
    fc->common--;
  return fc->count;
}

/**
 * @brief Writes dir + the first `len` bytes of `name` into the prompt
 * buffer
 * @return the new length of the buffer, in characters
 */
static int setPromptPath(Utf8Char *buf, const char *dir, const char *name,
                         size_t len) {
  char *joined = galloc(strlen(dir) + len + 1);
  Utf8Char *as_utf8;
  int buf_len;
  if (!joined)
    return utf8StringLen(buf) - 1;
  strcpy(joined, dir);
  strncat(joined, name, len);
  as_utf8 = stringToUtf8((unsigned char *)joined);
  gfree(joined);
  buf_len = utf8Printf(buf, PATH_MAX, "%u", as_utf8);
  gfree(as_utf8);
  return buf_len;
}

/**
 * @brief Shows TAB completion's matches in the help panel (see
 * whichKeyDraw()), or hides them when `fc` is NULL.
 */
static void showMatches(const FileCompletion *fc, const int selected) {
  E.prompt_matches = fc ? fc->names : NULL;
  E.prompt_match_count = fc ? fc->count : 0;
  E.prompt_match_selected = fc ? selected : -1;
}

/**
 * @brief Displays an interactive prompt and returns user input
 * @details Allows the user to enter text in a prompt with optional path
 * completion via Tab key. Supports backspace, delete, and escape key handling.
 * Dynamically allocates memory for the input buffer.
 * @param prompt The prompt message format string (printf-style)
 * @param placeHolder Initial text to display in the input buffer
 * @param bPathMode If non-zero, enables Tab key file path completion
 * @return Pointer to the user-entered text (dynamically allocated), or NULL if:
 *         - User pressed ESC to cancel
 *         - Input buffer is empty when Enter is pressed
 * @note Caller is responsible for bFreeing the returned string
 * @note Uses editorReadKey() for input and editorRefreshScreen() for display
 */
Utf8Char *editorPrompt(const char *prompt, Utf8Char *placeHolder,
                       char bPathMode) {
  return editorPromptEx(prompt, placeHolder, bPathMode, 0);
}

/**
 * @brief editorPrompt(), optionally accepting an empty answer
 * @param allowEmpty If non-zero, ENTER on an empty input returns an empty
 * string (only ESC returns NULL) — for answers where "nothing" is valid,
 * like the replacement text of a query-replace.
 */
Utf8Char *editorPromptEx(const char *prompt, Utf8Char *placeHolder,
                         char bPathMode, int allowEmpty) {
  Utf8Char *buf = gcalloc(PATH_MAX, sizeof(Utf8Char));
  int buf_len = 0;
  Utf8Char *c = NULL;
  Utf8Char fallback;
  Utf8Char path[PATH_MAX];
  char *pwd;
  char *buf_str;
  char *path_str;
  int absolute;
  // TAB completion: the matches of the last TAB, and which one a repeated
  // TAB is showing (-1: none yet, the buffer holds their common prefix).
  FileCompletion fc = {0};
  int cycle = -1;
  int last_was_tab = 0;
  if (placeHolder != NULL) {
    buf_len = utf8Printf(buf, PATH_MAX, "%u",
                         placeHolder); // zero not counted by snprintf
  }
  // Publish the in-progress input so the which-key panel can filter its
  // candidates on it live. Borrowed, not owned — cleared on every exit path
  // below, before `buf` is returned to the caller or freed.
  E.prompt_input = buf;
  while (1) {
    editorShowStatus(prompt, buf);
    editorRefreshScreen();
    c = editorReadKey();
    // Alt+a types "a" here too, Shift+Tab completes like TAB.
    if (keyFallback(c, &fallback))
      *c = fallback;
    if (E.prompt_is_command && c->length == 1 &&
        (*c->character == ARROW_DOWN || *c->character == ARROW_UP)) {
      // M-x: choose which match ENTER runs (whichKeyCommandPick clamps it)
      E.prompt_command_selected += *c->character == ARROW_DOWN ? 1 : -1;
      if (E.prompt_command_selected < 0)
        E.prompt_command_selected = 0;
    } else if (*c->character == DEL_KEY || *c->character == BACKSPACE) {
      if (buf_len != 0) {
        --buf_len;
        END_OF_STRING(buf[buf_len]);
      }
      E.prompt_command_selected = 0;
    } else if (*c->character == ESCAPE) {
      editorSetStatusMessage("Aborted");
      gfree(c);
      fileCompletionFree(&fc);
      showMatches(NULL, -1);
      gfree(buf);
      E.prompt_input = NULL;
      return NULL;
    } else if (*c->character == '\r') {
      if (buf_len != 0 || allowEmpty) {
        editorSetStatusMessage("");
        gfree(c);
        fileCompletionFree(&fc);
        showMatches(NULL, -1);
        E.prompt_input = NULL;
        return buf;
      }
    } else if (bPathMode && *c->character == '\t' && last_was_tab &&
               fc.count > 1) {
      // Repeated TAB on an ambiguous prefix: step through the matches.
      cycle = (cycle + 1) % fc.count;
      buf_len = setPromptPath(buf, fc.dir, fc.names[cycle],
                              strlen(fc.names[cycle]));
    } else if (bPathMode && *c->character == '\t') {
      // Completion of first path
      // getenv is allocating memory
      buf_str = (char *)utf8ToString(buf);
      absolute = os_path_is_absolute(buf_str);
      gfree(buf_str);
      if (!absolute) {
        pwd = editorGetCwd(); // not $PWD: Windows shells don't set it
        appDebug("%s\n", pwd ? pwd : "");
        // Replace path by pwd + last word
        utf8Printf(path, PATH_MAX, "%s/%u", pwd ? pwd : ".", buf);
        gfree(pwd);
      } else {
        // already absolute path
        utf8Printf(path, PATH_MAX, "%u", buf);
      }
      // Complete as far as all matches agree; a single match is completed
      // whole. Another TAB then cycles through the matches.
      fileCompletionFree(&fc);
      cycle = -1;
      path_str = (char *)utf8ToString(path);
      if (fileCompletionMatches(path_str, &fc) > 0)
        buf_len = setPromptPath(buf, fc.dir, fc.names[0], fc.common);
      else
        buf_len = utf8Printf(buf, PATH_MAX, "%u", path);
      gfree(path_str);
    } else if (utf8IsPrintable(c) && buf_len < PATH_MAX - 1) {
      // Not an arrow, F-key or other key with no text of its own. A full
      // buffer takes no more: its last place is the terminator's.
      (buf + buf_len)->length = c->length;
      memcpy((buf + buf_len)->character, c->character, c->length);
      buf_len++;
      // What follows may be left from a longer path a TAB showed before.
      END_OF_STRING(buf[buf_len]);
      E.prompt_command_selected = 0;
    }
    // A 0 character is editorReadKey()'s "no key came in time": it
    // mustn't end a run of TABs, or a second TAB pressed after a pause
    // completed again instead of cycling.
    if (*c->character) {
      last_was_tab = bPathMode && *c->character == '\t';
      // The list stays up while TAB is pressed; any other key edits the
      // path, which makes it stale.
      showMatches(last_was_tab ? &fc : NULL, cycle);
    }
    gfree(c);
  }
}

/**
 * @brief Does this binding apply in `buf`?
 * @return 0 if it doesn't, 1 for a global binding, 2 for one scoped to the
 * buffer's file extension (which takes precedence over a global one)
 */
int keyBindScope(const struct keyBind_t *kb, const struct buffer_t *buf) {
  char ext[32];
  char needle[34];
  if (!kb->extensions)
    return 1;
  if (!buf || !utf8FilenameExtension(buf->filename, ext, sizeof(ext)))
    return 0;
  snprintf(needle, sizeof(needle), " %s ", ext);
  return strstr(kb->extensions, needle) ? 2 : 0;
}

/**
 * @brief Executes the command bound to a key sequence
 * @details Searches the keybinding table for a matching key sequence and
 * prefix state, then evaluates the associated Lisp command. A binding
 * scoped to the active buffer's extension (map-key's 4th argument) wins
 * over a global one.
 * @param key_sequence The string representation of the key sequence
 * @return 1 if a matching keybinding was found and executed, 0 otherwise
 * @note Updates global editor state E (prefix_state)
 * @note Uses Lisp interpreter to evaluate bound commands
 */
int executeKeyBind(char *key_sequence) {
  int i;
  int previous_state = 0;
  int found = -1;
  int found_scope = 0;
  int scope;
  long mark;
  LispError error = LISP_ERROR_NONE;
  Lisp command;
  int is_form;
  const struct buffer_t *buf = bufferFindById(splitScreenGetActivePane()->buffer_id);
  for (i = 0; i < E.number_of_keybinds; ++i) {
    if (strcmp(key_sequence, E.key_binds[i].key_sequence) != 0)
      continue;
    if ((E.key_binds[i].prefix_id != starPrefixId()) &&
        (E.prefix_state != E.key_binds[i].prefix_id))
      continue;
    scope = keyBindScope(&E.key_binds[i], buf);
    if (scope > found_scope) {
      found = i;
      found_scope = scope;
    }
  }
  if (found < 0)
    return 0;

  previous_state = E.prefix_state;
  // A function (or its name) is called. A quoted form, '(move-cursor "up"),
  // is evaluated, then what it gives is called if that is a function.
  mark = lispErrorMark();
  command = E.key_binds[found].command;
  is_form = lisp_is_pair(command);
  if (is_form)
    command = lisp_eval(command, &error, E.ctx);
  if (error == LISP_ERROR_NONE &&
      (!is_form || lisp_type(command) == LISP_LAMBDA ||
       lisp_type(command) == LISP_FUNC))
    lisp_eval(lisp_cons(command, lisp_null(), E.ctx), &error, E.ctx);
  lispErrorReport(key_sequence, error, mark);
  // Sticky prefixes (see add-prefix) skip the auto-reset — they're
  // meant to stay active across keystrokes that don't themselves
  // change the prefix (e.g. arrow-key navigation in a sidebar),
  // unlike a one-shot "user"-style CTRL-x <key> prefix.
  if (E.prefix_state == previous_state &&
      !E.prefix[E.key_binds[found].prefix_id].sticky)
    E.prefix_state = 0;
  return 1;
}

/**
 * @brief Scrolls the active pane's view by `lines` (negative: up), keeping
 * the cursor where it is unless it would leave the pane, in which case it
 * stays on the pane's first/last line.
 * @details Sets both halves of editorScroll()'s invariant (buf->y ==
 * cursor_y + y_offset) together, as editor-recenter does, so its per-frame
 * fixup doesn't scroll the view back to where the cursor was. Stops once
 * the last line reaches the bottom of the pane. A terminal pane is left
 * alone: its rows follow the shell, not a cursor the editor moves.
 */
void editorScrollView(const int lines) {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf;
  int offset;
  int max_offset;
  int current;

  if (!active || active->height < 1)
    return;
  buf = bufferFindById(active->buffer_id);
  if (!buf || buf->type == TERMINAL_BUFF || buf->numrows == 0)
    return;

  // Counted in rows on screen: what a fold hides takes none.
  max_offset = foldVisibleOffset(buf, foldVisibleHeader(buf, buf->numrows - 1), -(active->height - 1));
  current = foldVisibleHeader(buf, active->y_offset < buf->numrows ? active->y_offset : buf->numrows - 1);
  if (max_offset < current)
    max_offset = current; // already past it (editor-recenter): don't jump
  offset = foldVisibleOffset(buf, current, lines);
  if (offset > max_offset)
    offset = max_offset;
  if (offset < 0)
    offset = 0;

  if (buf->y < offset)
    buf->y = offset;
  if (foldVisibleBetween(buf, offset, buf->y) > active->height - 1)
    buf->y = foldVisibleOffset(buf, offset, active->height - 1);
  if (buf->y > buf->numrows - 1)
    buf->y = buf->numrows - 1;
  if (buf->x > buf->row[buf->y].size)
    buf->x = buf->row[buf->y].size;

  active->y_offset = offset;
  active->cursor_y = foldVisibleBetween(buf, offset, buf->y);
}

/**
 * @brief Gives focus to the pane under the last mouse report.
 * @return 1 if the pointer was over a pane, 0 otherwise (a divider, the
 * status bar, the message line).
 */
int editorMouseFocusPane(void) {
  const int index = splitScreenPaneAt(E.mouse_row, E.mouse_col);
  if (index < 0)
    return 0;
  splitScreenFocusPane(index);
  // The buffer's x/y become this pane's cursor before anything moves it.
  splitScreenSyncCursor();
  return 1;
}

/**
 * @brief The character under the last mouse report, as a position in
 * `buf` as shown in `pane`: past the end of a line, its end; below the last
 * line, the last line; on the line-number gutter, the first column shown.
 * @details The row is not clamped to the pane: a drag above or below it
 * lands one line outside the view, which scrolls it (editorScroll()).
 */
static void mouseTarget(const EditorPane *pane, const struct buffer_t *buf, int *y, int *x) {
  int row = E.mouse_row - pane->origin_y;
  int column = E.mouse_col - pane->origin_x - editorGutterWidth(buf);

  if (row < 0)
    row = -1;
  else if (row > pane->height)
    row = pane->height;
  // `row` is a screen row: count visible rows, not file rows, from the top.
  *y = foldVisibleOffset(buf, foldVisibleHeader(buf, pane->y_offset), row);
  if (*y > buf->numrows - 1)
    *y = buf->numrows - 1;
  if (*y < 0)
    *y = 0;
  if (column < 0)
    column = 0;
  column += pane->x_offset;
  *x = utf8IndexAtColumn(buf->row[*y].characters, buf->row[*y].size, column);
}

/**
 * @brief A click on the "⋯ N lines" after a folded line, or right of it,
 * opens the fold; a click on the text or just past its end only places the
 * cursor.
 * @details Not limited to the marker's own columns: inlay hints and the
 * debugger's values push it right.
 * @param y The row the click is on
 * @return 1 if it opened one (the cursor is on its header)
 */
static int mouseOpenFold(const EditorPane *pane, struct buffer_t *buf, const int y) {
  const Row *row = &buf->row[y];
  const int column = E.mouse_col - pane->origin_x - editorGutterWidth(buf) + pane->x_offset;
  if (E.mouse_row >= pane->origin_y + pane->height || foldHiddenCount(buf, y) == 0 ||
      column < utf8ColumnOf(row->characters, row->size, row->size) + 2)
    return 0;
  foldExpand(buf, y);
  buf->y = y;
  buf->x = row->size;
  return 1;
}

/**
 * @brief Focuses the pane under the last mouse report and puts the cursor
 * on the character there: past the end of a line, at its end; below the
 * last line, on the last line; on the line-number gutter, at the first
 * column shown. A click on a sticky-scroll row goes to the definition
 * line it shows.
 */
void editorMouseSetCursor(void) {
  EditorPane *active;
  struct buffer_t *buf;
  int sticky_rows[STICKY_MAX];
  int sticky_n;
  int pane_row;
  int y;
  int x;

  if (!editorMouseFocusPane())
    return;
  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf || buf->type == TERMINAL_BUFF || buf->numrows == 0)
    return;

  pane_row = E.mouse_row - active->origin_y;
  sticky_n = editorPaneStickyRows(active, buf, sticky_rows);
  if (pane_row < sticky_n) {
    // editorScroll() brings the definition into view.
    buf->y = sticky_rows[pane_row];
    buf->x = 0;
    return;
  }
  // The target is on screen (or the line end left of it), so
  // editorScroll() walks the cursor there without scrolling.
  mouseTarget(active, buf, &y, &x);
  if (mouseOpenFold(active, buf, y))
    return;
  buf->y = y;
  buf->x = x;
}

// What a drag extends by: characters, words (after a double click), lines
// (after a triple click).
enum { SELECT_NONE, SELECT_CHARS, SELECT_WORDS, SELECT_LINES };

// The selection a press started, which dragging grows. The range is the
// unit first selected (a word, a line, or the point clicked), in document
// order.
static struct {
  int mode;
  int buffer_id;
  int from_y, from_x, to_y, to_x;
  // For telling a double click from two single ones.
  int last_row, last_col, last_buffer_id, count;
  long long last_ms;
} s_select;

// Whether a is before b in the document.
static int positionBefore(const int ay, const int ax, const int by, const int bx) {
  return ay < by || (ay == by && ax < bx);
}

// 0 blank, 1 part of a word, 2 punctuation: a double click takes a run of
// one kind.
static int charClass(const Utf8Char *c) {
  if (c->length == 1 && (c->character[0] == ' ' || c->character[0] == '\t'))
    return 0;
  return is_word_char(c) ? 1 : 2;
}

/**
 * @brief The unit of `mode` that holds the position (y, x): the point
 * itself, the word or run of blanks or punctuation around it, or its whole
 * line, newline included except on the last line.
 */
static void selectionUnit(const struct buffer_t *buf, const int mode, const int y, const int x,
                          int *from_y, int *from_x, int *to_y, int *to_x) {
  const Row *row = &buf->row[y];
  int start = x;
  int end = x;

  *from_y = *to_y = y;
  if (mode == SELECT_LINES) {
    *from_x = 0;
    if (y + 1 < buf->numrows) {
      *to_y = y + 1;
      *to_x = 0;
    } else {
      *to_x = row->size;
    }
    return;
  }
  if (mode == SELECT_WORDS && row->size > 0) {
    int cls;
    if (start >= row->size)
      start = end = row->size - 1;
    cls = charClass(&row->characters[start]);
    while (start > 0 && charClass(&row->characters[start - 1]) == cls)
      start--;
    while (end < row->size && charClass(&row->characters[end]) == cls)
      end++;
    *from_x = start;
    *to_x = end;
    return;
  }
  *from_x = *to_x = x;
}

// Selects from (from_y, from_x) with the cursor at (to_y, to_x): the mark
// at the first, point at the second. Nothing is selected when they match.
static void selectRange(struct buffer_t *buf, const int from_y, const int from_x, const int to_y,
                        const int to_x) {
  buf->mark_y = from_y;
  buf->mark_x = from_x;
  buf->y = to_y;
  buf->x = to_x;
  buf->mark_active = from_y != to_y || from_x != to_x;
}

/**
 * @brief A left button press: places the cursor, and starts a selection a
 * drag will grow. A double click selects the word, a triple click the line,
 * Shift+click extends the selection (or the region from the cursor) to the
 * pointer.
 */
static void mouseClick(void) {
  EditorPane *active;
  struct buffer_t *buf;
  int sticky_rows[STICKY_MAX];
  int y;
  int x;
  int unit[4];
  const long long now = os_monotonic_ms();
  const int shift = (E.mouse_mods & KEY_MOD_SHIFT) != 0;

  s_select.mode = SELECT_NONE;
  if (!editorMouseFocusPane())
    return;
  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf || buf->type == TERMINAL_BUFF || buf->numrows == 0)
    return;

  if (editorPaneStickyRows(active, buf, sticky_rows) > E.mouse_row - active->origin_y) {
    buf->mark_active = 0;
    editorMouseSetCursor();
    return;
  }
  mouseTarget(active, buf, &y, &x);
  if (mouseOpenFold(active, buf, y)) {
    buf->mark_active = 0;
    return;
  }

  // The count goes 1, 2, 3 and back to 1.
  if (s_select.last_buffer_id == buf->buffer_id && s_select.last_row == E.mouse_row &&
      s_select.last_col == E.mouse_col && now - s_select.last_ms <= MOUSE_MULTI_CLICK_MS)
    s_select.count = s_select.count % 3 + 1;
  else
    s_select.count = 1;
  s_select.last_buffer_id = buf->buffer_id;
  s_select.last_row = E.mouse_row;
  s_select.last_col = E.mouse_col;
  s_select.last_ms = now;
  s_select.buffer_id = buf->buffer_id;

  if (s_select.count == 1 && shift) {
    // The selection's far end stays where it was: the mark, or the cursor
    // if there was none.
    if (!buf->mark_active) {
      buf->mark_y = buf->y;
      buf->mark_x = buf->x;
    }
    s_select.mode = SELECT_CHARS;
    s_select.from_y = s_select.to_y = buf->mark_y;
    s_select.from_x = s_select.to_x = buf->mark_x;
    selectRange(buf, buf->mark_y, buf->mark_x, y, x);
    return;
  }

  s_select.mode = s_select.count == 1 ? SELECT_CHARS
                  : s_select.count == 2 ? SELECT_WORDS
                                        : SELECT_LINES;
  selectionUnit(buf, s_select.mode, y, x, &unit[0], &unit[1], &unit[2], &unit[3]);
  s_select.from_y = unit[0];
  s_select.from_x = unit[1];
  s_select.to_y = unit[2];
  s_select.to_x = unit[3];
  selectRange(buf, unit[0], unit[1], unit[2], unit[3]);
}

/**
 * @brief The pointer moved with the left button down: the selection runs
 * from where the press began (a whole word or line after a double or triple
 * click) to the pointer, in the pane the press was in however far the
 * pointer has gone since.
 */
static void mouseDrag(void) {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = bufferFindById(active->buffer_id);
  int y;
  int x;
  int unit[4];

  if (s_select.mode == SELECT_NONE || !buf || buf->buffer_id != s_select.buffer_id ||
      buf->numrows == 0)
    return;
  mouseTarget(active, buf, &y, &x);
  selectionUnit(buf, s_select.mode, y, x, &unit[0], &unit[1], &unit[2], &unit[3]);
  if (positionBefore(y, x, s_select.from_y, s_select.from_x))
    // Dragged back over the start: the other end of the first unit is the
    // mark, the cursor the start of the unit under the pointer.
    selectRange(buf, s_select.to_y, s_select.to_x, unit[0], unit[1]);
  else
    selectRange(buf, s_select.from_y, s_select.from_x, unit[2], unit[3]);
}

/**
 * @brief What a mouse key does when no keybind claims it: the wheel
 * scrolls the pane under the pointer (focusing it), a left click places
 * the cursor and a drag selects (see mouseClick()), anything else is
 * dropped.
 */
static void mouseDefault(const unsigned char key) {
  switch (key) {
  case WHEEL_UP:
    if (editorMouseFocusPane())
      editorScrollView(-MOUSE_SCROLL_LINES);
    break;
  case WHEEL_DOWN:
    if (editorMouseFocusPane())
      editorScrollView(MOUSE_SCROLL_LINES);
    break;
  case MOUSE_LEFT:
    mouseClick();
    break;
  case MOUSE_DRAG:
    mouseDrag();
    break;
  default:
    break;
  }
}

static void ptyForwardKey(struct buffer_t *buf, Utf8Char *key) {
  char seq[24];
  // Back to what the terminal sent (xterm's sequences), so the program in
  // the pane sees F5 as F5 and Alt+f as ESC f.
  const int len = keyEscapeSequence(key, seq, sizeof(seq));
  if (len > 0)
    ptySessionWrite(buf, seq, len);
}

/**
 * @brief Asks for signature help when `key` just opened a call's argument
 * list or started its next argument — i.e. it was "(" or "," and that's
 * what now sits right before the cursor, however it got inserted (plain
 * typing, or a binding such as smart_delimiters' "(" that also inserts
 * the ")"). Off with (define LSP-SIGNATURE-HELP #f).
 */
static void maybeRequestSignatureHelp(struct buffer_t *buf, const Utf8Char *key) {
  unsigned char ch;
  LspClient *lsp = lspClientForBuffer(buf);
  if (!E.constantes.LSP || !E.constantes.LSP_SIGNATURE_HELP || !lsp ||
      lsp->state != LSP_READY || !buf || !buf->b_lsp_open)
    return;
  if (key->length != 1 || (key->character[0] != '(' && key->character[0] != ','))
    return;
  if (buf->y >= buf->numrows || buf->x <= 0 || buf->x > buf->row[buf->y].size)
    return;
  ch = buf->row[buf->y].characters[buf->x - 1].character[0];
  if (ch != key->character[0])
    return;
  lspRequestSignatureHelp(lsp, buf, buf->y, buf->x);
}

/**
 * @brief Inserts a paste that starts with `first` into `buf`, all of it at
 * once: as it is (no key binding, indentation or closing bracket) and
 * undone in one step.
 */
static void insertPaste(struct buffer_t *buf, const Utf8Char *first) {
  Utf8Char key = *first;
  Utf8Char *next;
  char *text = NULL;
  char *grown;
  size_t len = 0;
  size_t cap = 0;
  int after_cr = 0;
  const int target = buf->buffer_id;
  // A sticky prefix (the explorer, *settings*, ...) takes keys, not text: a
  // paste there is read to its end and dropped, as typing it would be.
  const int dropped = E.prefix_state != 0 && E.prefix[E.prefix_state].sticky;

  for (;;) {
    if (len + sizeof(key.character) + 1 > cap) {
      cap = cap ? cap * 2 : 256;
      grown = grealloc(text, cap);
      if (!grown)
        break;
      text = grown;
    }
    // A terminal sends Enter's CR for a line break; CRLF is one too.
    if (key.length == 1 && key.character[0] == '\r')
      text[len++] = '\n';
    else if (key.character[0] != 0 &&
             !(after_cr && key.length == 1 && key.character[0] == '\n')) {
      memcpy(text + len, key.character, (size_t)key.length);
      len += (size_t)key.length;
    }
    after_cr = key.length == 1 && key.character[0] == '\r';
    if (!editorPasteContinues())
      break;
    next = editorReadKey();
    key = *next;
    gfree(next);
  }
  if (!text)
    return;
  text[len] = '\0';

  // Reading may have served other daemon windows, which can close buffers:
  // the paste goes only into the one it was aimed at.
  buf = bufferFindById(splitScreenGetActivePane()->buffer_id);
  if (dropped || !buf || buf->buffer_id != target || buf->type == TERMINAL_BUFF) {
    gfree(text);
    return;
  }
  if (E.prefix_state != 0)
    E.prefix_state = 0; // CTRL-x, then a paste

  E.lsp_completion.visible = 0;
  E.lsp_info.visible = 0;
  lspCancelScheduledCompletion();
  wordCompletionCancel();
  if (buf->state == READ_ONLY) {
    bufferInsertChar(&key); // changes nothing, says why
  } else {
    snippetReplaceSelection(buf);
    bufferInsertText(buf, text);
    buf->b_has_changed = 1;
    E.quit_times_buffer = E.constantes.QUIT_TIMES;
  }
  gfree(text);
}

/**
 * @brief Processes a single keypress from the user
 * @details Reads a key, checks if it matches any registered keybinding,
 * and either executes the bound command or inserts the character. Resets
 * the quit buffer counter on successful key processing.
 * @note Updates global editor state E
 * @note Calls editorReadKey() to get input and editorInsertChar() for unbound
 * keys
 */
void editorProcessKeypress() {
  Utf8Char *c;
  Utf8Char *typed;
  Utf8Char fallback;
  EditorPane *active;
  struct buffer_t *buf;
  CompletionItem *item;
  Row *row;
  int i;
  int first_buffer_id;
  struct buffer_t *b;
  int is_printable;
  int is_word;
  int should_trigger_completion;
  const char *trig;
  int trig_len;
  int match;
  int k;
  LspClient *lsp;
  struct prefix_t term_prefix;

  // Focus may have moved since the last key: each pane its own cursor.
  splitScreenSyncCursor();
  macroNoteKeySequenceStart();
  c = editorReadKey();

  // Modal: while the buffer switcher is open, it owns every key —
  // checked before anything else so it can't be shadowed by a
  // keybind or by LSP completion.
  if (bufferSwitcherHandleKey(c)) {
    gfree(c);
    return;
  }

  // Same reasoning as the buffer switcher above — the generic list
  // popup is modal too, so it gets first refusal on every key.
  if (listPopupHandleKey(c)) {
    gfree(c);
    return;
  }

  // ...and the fuzzy file finder, likewise modal — it needs every
  // printable key to build its query, so it can't sit behind keybind
  // dispatch.
  if (fileFinderHandleKey(c)) {
    gfree(c);
    return;
  }

  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);

  // A paste goes in whole. Prompts and popups read it key by key, like
  // typing, and a terminal pane's program gets it that way below.
  if (editorKeyWasPasted() && buf && buf->type != TERMINAL_BUFF) {
    insertPaste(buf, c);
    gfree(c);
    return;
  }

  // The completion popup: the server's items, the project's words, or both.
  // A popup of words alone hasn't been picked from yet (selected is -1):
  // ENTER then stays a newline.
  if (E.lsp_completion.visible) {
    if (*c->character == '\r' && E.lsp_completion.selected >= 0 &&
        E.lsp_completion.selected < E.lsp_completion.count) {
      item = &E.lsp_completion.items[E.lsp_completion.selected];
      lspAcceptCompletion(buf, item);
      E.lsp_completion.visible = 0;
      gfree(c);
      return;
    }

    if (lspUiHandleKey(&E.lsp_completion, c)) {
      gfree(c);
      return;
    }
  }

  // Hover / signature popup: ESC closes it (and goes no further); any other
  // key also closes a hover, then carries on as usual.
  if (lspUiInfoHandleKey(&E.lsp_info, c)) {
    gfree(c);
    return;
  }

  // Mouse reports: a keybind ("WHEEL-UP", "MOUSE-LEFT", ...) wins,
  // otherwise the built-in behavior. Never typed, and never forwarded to
  // a terminal buffer's shell as a stray byte.
  if (c->length == 1 && IS_MOUSE_KEY(c->character[0])) {
    if (!executeKeyBind(keyToString(c)))
      mouseDefault(c->character[0]);
    gfree(c);
    return;
  }

  E.dirty = 0;
  if (E.buffers != NULL) {
    first_buffer_id = E.buffers->buffer_id;
    b = E.buffers;
    do {
      E.dirty += b->dirty;
      b = b->next;
    } while (b->buffer_id != first_buffer_id);
  }

  // TAB / SHIFT-TAB move through the stops of a snippet being filled in.
  if (E.prefix_state == 0 && snippetHandleKey(buf, keyToString(c))) {
    gfree(c);
    return;
  }

  if (executeKeyBind(keyToString(c))) {
    // The binding may have killed `buf` (q in *packages*) or switched the
    // pane to another buffer: look the active one up again.
    buf = bufferFindById(splitScreenGetActivePane()->buffer_id);
    // "(" is usually bound (smart_delimiters inserts the pair), so it
    // never reaches the plain-insert path below.
    maybeRequestSignatureHelp(buf, c);
    gfree(c);
    return;
  }

  // An unbound modified key acts as it did before keys carried every
  // modifier (keyFallback()): Ctrl+Up as Up, Alt+a types "a". A terminal
  // pane still gets the whole key.
  typed = c;
  if (keyFallback(c, &fallback)) {
    typed = &fallback;
    if (executeKeyBind(keyToString(typed))) {
      gfree(c);
      return;
    }
  }

  if (buf->type == TERMINAL_BUFF) {
    // A chord started in the terminal pane (CTRL-x p, CTRL-x h, ...) and
    // this key isn't bound under it: the same one-shot consumption as the
    // file-buffer case below, back to the pane's own "term" keys. Forwarding
    // it to the shell instead left the prefix pending for good: everything
    // typed went to the shell (or ran that prefix's commands), and CTRL-x
    // CTRL-c couldn't quit since CTRL-x isn't bound under "help",
    // "project", ...
    if (E.prefix_state != 0 && !E.prefix[E.prefix_state].sticky) {
      term_prefix = find_prefix("term");
      if (E.prefix_state != term_prefix.prefix_id) {
        E.prefix_state = term_prefix.prefix_id != -1 ? term_prefix.prefix_id : 0;
        gfree(c);
        return;
      }
    }
    // Cmd/Win keys are the editor's: a shell has no use for them.
    if (!(IS_MOD_KEY(c) && (c->character[1] & KEY_MOD_SUPER)))
      ptyForwardKey(buf, c);
    gfree(c);
    return;
  }
  *c = *typed;

  // A prefix is pending (e.g. CTRL-x's "user") and this key isn't bound
  // under it — it's not a valid continuation of whatever command was
  // being chorded, so it must not fall through to normal editing below.
  // It used to: every key unbound under the active prefix landed here and
  // got inserted as a literal character (silently, since bufferInsertChar
  // only refuses TERMINAL_BUFF — a real, writable FILE_BUFF took it
  // without complaint), while prefix_state stayed exactly as pending as
  // before. A user who fat-fingers or hesitates mid-chord — or just
  // returns after stepping away with CTRL-x half-pressed — would see every
  // subsequent keystroke seemingly do nothing (CTRL-x CTRL-c doesn't fire
  // "CTRL-x" isn't bound under "user") while actually typing garbage into
  // the open file one character at a time, looking exactly like a freeze
  // with no visible cause. A one-shot prefix (the default — see
  // add-prefix's doc comment) is only ever good for a single follow-up
  // key, matched or not, so consume it here the same way executeKeyBind()
  // already does on a successful match; a sticky prefix (search, explorer)
  // stays active, same as it already does through a match.
  if (E.prefix_state != 0) {
    if (!E.prefix[E.prefix_state].sticky)
      E.prefix_state = 0;
    gfree(c);
    return;
  }

  is_printable = utf8IsPrintable(c);
  is_word = is_word_char(c);

  if (is_printable) {
    bufferInsertChar(c);
    E.quit_times_buffer = E.constantes.QUIT_TIMES;
  }

  should_trigger_completion =
      E.constantes.LSP && buf->b_lsp_open && is_printable && is_word;

  // Word-char keystrokes aren't the only thing worth asking the
  // server about — member-access completion (by far the most common
  // trigger in most languages: "obj." in Python, "->"/"::" in C++)
  // fires on punctuation instead. Check the server's own advertised
  // trigger strings against the text ending at the cursor now that
  // this keystroke has actually been inserted.
  lsp = lspClientForBuffer(buf);
  if (!should_trigger_completion && E.constantes.LSP && buf->b_lsp_open &&
      is_printable && lsp && buf->numrows > 0 &&
      buf->y < buf->numrows) {
    row = &buf->row[buf->y];
    for (i = 0;
         i < lsp->num_trigger_chars && !should_trigger_completion;
         i++) {
      trig = lsp->trigger_chars[i];
      trig_len = (int)strlen(trig);
      if (trig_len == 0 || trig_len > buf->x)
        continue;

      match = 1;
      for (k = 0; k < trig_len; k++) {
        if (row->characters[buf->x - trig_len + k].character[0] !=
            (unsigned char)trig[k]) {
          match = 0;
          break;
        }
      }
      if (match)
        should_trigger_completion = 1;
    }
  }

  maybeRequestSignatureHelp(buf, c);

  gfree(c);
  c = NULL;

  // Debounced: this only (re)starts an idle timer. The actual
  // didChange+completion round-trip fires from lspCompletionDebounceTick()
  // once typing pauses, instead of on every single keystroke.
  if (E.constantes.LSP && lsp) {
    if (should_trigger_completion && lsp->state == LSP_READY)
      lspScheduleCompletion();
    else
      lspCancelScheduledCompletion();
  }

  // The project's words, with or without a server: a word character typed
  // in a file starts the timer, anything else stops it.
  if (buf->type == FILE_BUFF && is_printable && is_word)
    wordCompletionSchedule();
  else
    wordCompletionCancel();
}
