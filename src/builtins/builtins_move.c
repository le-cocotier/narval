/**
 * @file builtins_move.c
 * @brief Lisp builtins that move, search and look
 * @details Cursor movement, go to line, the cursor's position and a line's text,
 * the buffer-find family, project search and query-replace, scrolling, mouse
 * reports and pane geometry.
 */

#include "builtins/builtins.h"
#include "buffer/buffer.h"
#include "buffer/fold.h"
#include "core/editor_op.h"
#include "base/define.h"
#include "base/galloc.h"
#include "core/input.h"
#include "base/project_files.h"
#include "project/jumplist.h"
#include "project/project_search.h"
#include "buffer/replace.h"
#include "ui/split_screen.h"
#include "core/data.h"

#include <stdlib.h>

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

/**
 * @brief Lisp function to move cursor in a specified direction
 * @details Moves the editor cursor up, down, left, or right based on direction
 * string.
 * @param args Lisp list with one argument: direction string
 *        - "u": up, "d": down, "r": right, "l": left
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return Lisp boolean indicating whether movement was valid
 * @note Updates global editor state E
 * @see editorMoveCursor()
 */
Lisp moveCursor(const Lisp args, LispError *e, LispContext ctx) {
  const char *direction = lisp_string(lisp_car(args));
  int is_in = 0;
  switch (direction[0]) {
  case 'u':
    is_in = editorMoveCursor(ARROW_UP);
    break;
  case 'd':
    is_in = editorMoveCursor(ARROW_DOWN);
    break;
  case 'r':
    is_in = editorMoveCursor(ARROW_RIGHT);
    break;
  case 'l':
    is_in = editorMoveCursor(ARROW_LEFT);
    break;
  default:
    break;
  }
  return lisp_make_bool(is_in);
}

/**
 * @brief Lisp function to move cursor to beginning of line
 * @details Moves cursor to column 0 of the current line.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Updates global editor state E
 */
Lisp moveCursorBeginLine(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = bufferFindById(active->buffer_id);
  if (buf)
    buf->x = 0;
  return lisp_null();
}

/**
 * @brief Lisp function to move cursor to end of line
 * @details Moves cursor to the end of the current line content.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Updates global editor state E
 */
Lisp moveCursorEndLine(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = bufferFindById(active->buffer_id);
  if (buf && buf->y < buf->numrows)
    buf->x = buf->row[buf->y].size;
  return lisp_null();
}

/**
 * @brief Lisp function to move cursor up by one screen
 * @details Scrolls up one full screen height, moving cursor to top of visible
 * area.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Updates global editor state E
 * @see editorMoveCursor()
 */
Lisp editorMoveCursorPageUp(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active = splitScreenGetActivePane();
  int times;
  if (!bufferFindById(active->buffer_id))
    return lisp_null();
  active->cursor_y = active->y_offset;
  times = E.screenrows;
  while (--times) {
    editorMoveCursor(ARROW_UP);
  }
  return lisp_null();
}

/**
 * @brief Lisp function to move cursor down by one screen
 * @details Scrolls down one full screen height, moving cursor to bottom of
 * visible area.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Updates global editor state E
 * @see editorMoveCursor()
 */
Lisp editorMoveCursorPageDown(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active = splitScreenGetActivePane();
  const struct buffer_t *buffer = bufferFindById(active->buffer_id);
  int times;
  if (!buffer)
    return lisp_null();
  active->cursor_y = active->y_offset + E.screenrows - 1;
  if (active->cursor_y > buffer->numrows) {
    active->cursor_y = buffer->numrows;
  }
  times = E.screenrows;
  while (--times) {
    editorMoveCursor(ARROW_DOWN);
  }

  return lisp_null();
}

/**
 * @brief Lisp function to search for text
 * @details Wrapper around editorFind() for use in Lisp keybindings.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @see editorFind()
 */
Lisp bufferFind_L(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *buffer;
  appDebug("LispFind\n");
  active = splitScreenGetActivePane();
  buffer = bufferFindById(active->buffer_id);
  bufferFind(buffer);
  return lisp_null();
}

/**
 * @brief Lisp function to search for text
 * @details Wrapper around editorFind() for use in Lisp keybindings.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @see editorFind()
 */
Lisp bufferFindReverse_L(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *buffer;
  appDebug("LispFind\n");
  active = splitScreenGetActivePane();
  buffer = bufferFindById(active->buffer_id);
  bufferFindReverse(buffer);
  return lisp_null();
}

/**
 * @brief Lisp function to jump to the next occurrence of the word under
 * the cursor
 * @details (buffer-find-word) — whole word, case-sensitive, wraps around
 * the end of the buffer. Like Vim's *.
 * @see bufferFindWordAtCursor()
 */
Lisp bufferFindWord_L(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  active = splitScreenGetActivePane();
  bufferFindWordAtCursor(bufferFindById(active->buffer_id), 0);
  return lisp_null();
}

/**
 * @brief Lisp function to jump to the previous occurrence of the word
 * under the cursor
 * @details (buffer-find-word-reverse) — mirrors (buffer-find-word),
 * wrapping around the start of the buffer. Like Vim's #.
 * @see bufferFindWordAtCursor()
 */
Lisp bufferFindWordReverse_L(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  active = splitScreenGetActivePane();
  bufferFindWordAtCursor(bufferFindById(active->buffer_id), 1);
  return lisp_null();
}

Lisp editorMoveBegBuffer(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buffer = bufferFindById(active->buffer_id);
  if (!buffer)
    return lisp_null();
  buffer->x = 0;
  buffer->y = 0;
  editorGetPaneHeight(lisp_null(), &E.ctx_error, E.ctx);
  return lisp_null();
}

Lisp editorMoveEndBuffer(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buffer = bufferFindById(active->buffer_id);
  if (!buffer || buffer->numrows == 0)
    return lisp_null();
  buffer->x = buffer->row[buffer->numrows - 1].size;
  buffer->y = buffer->numrows - 1;
  return lisp_null();
}

// ─── Buffer/cursor introspection ───────────────────────────────────────────

/**
 * @brief Lisp function to read the text of a buffer line
 * @details (line-text) returns the current line; (line-text n) returns
 * line n (0-based). Out-of-range rows return an empty string rather than
 * erroring, so callers can write e.g. (line-text (- (cursor-row) 1))
 * near the top of a buffer without a separate bounds check.
 * @param args Lisp list of 0 or 1 arguments: ([row])
 * @return Lisp string
 */
Lisp lineTextAt(const Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = bufferFindById(active->buffer_id);
  int row;
  char *text;
  Lisp result;
  if (!buf)
    return lisp_make_string2("", ctx);

  row = lisp_is_pair(args) ? (int)lisp_int(lisp_car(args)) : buf->y;
  if (row < 0 || row >= buf->numrows)
    return lisp_make_string2("", ctx);

  text = (char *)utf8ToString(buf->row[row].characters);
  result = lisp_make_string2(text, ctx);
  gfree(text);
  return result;
}

/**
 * @brief Lisp function returning the cursor's 0-based row in the active buffer
 */
Lisp cursorRowLisp(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  const struct buffer_t *buf = bufferFindById(active->buffer_id);
  return lisp_make_int(buf ? buf->y : 0);
}

/**
 * @brief Lisp function returning the cursor's 0-based column in the active
 * buffer
 */
Lisp cursorColLisp(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  const struct buffer_t *buf = bufferFindById(active->buffer_id);
  return lisp_make_int(buf ? buf->x : 0);
}

/**
 * @brief Lisp function returning the active buffer's row count
 */
Lisp bufferLineCountLisp(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  const struct buffer_t *buf = bufferFindById(active->buffer_id);
  return lisp_make_int(buf ? buf->numrows : 0);
}

/**
 * @brief Lisp function returning the active buffer's absolute file path
 * @details Empty string for a buffer with no backing file (e.g. a
 * terminal buffer never gets a real path here).
 */
Lisp bufferFilenameLisp(Lisp args, LispError *e, const LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = bufferFindById(active->buffer_id);
  char *text;
  Lisp result;
  if (!buf || !buf->fullname)
    return lisp_make_string2("", ctx);

  text = (char *)utf8ToString(buf->fullname);
  result = lisp_make_string2(text, ctx);
  gfree(text);
  return result;
}

/**
 * @brief Lisp function to move the cursor to an arbitrary row/col
 * @details (editor-goto-line row [col]) — row is 0-based and clamped to
 * the buffer's line range; col defaults to 0 and is clamped to that row's
 * length. Doesn't touch scroll offsets directly — editorScroll() brings
 * the new position into view on the next redraw, same as any other
 * cursor-moving builtin.
 * @param args Lisp list of 1 or 2 arguments: (row [col])
 * @return lisp_null()
 */
Lisp editorGotoLine(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buffer = bufferFindById(active->buffer_id);
  int row;
  int col;
  if (!buffer || buffer->numrows == 0)
    return lisp_null();

  row = (int)lisp_int(lisp_car(args));
  if (row < 0)
    row = 0;
  if (row >= buffer->numrows)
    row = buffer->numrows - 1;

  args = lisp_cdr(args);
  col = lisp_is_pair(args) ? (int)lisp_int(lisp_car(args)) : 0;
  if (col < 0)
    col = 0;
  if (col > buffer->row[row].size)
    col = buffer->row[row].size;

  buffer->y = row;
  buffer->x = col;
  return lisp_null();
}

/**
 * @brief Lisp function to search the whole project for a literal string
 * @details (project-search) prompts for the text, greps from the project
 * root down (git grep inside a repo, the project walker otherwise), and
 * shows the hits in a "*search*" buffer grouped by file. See
 * project_search.c for what runs and why. (project-search "text") searches
 * for that text without prompting.
 * @param args Lisp arguments: optionally the text
 * @return the number of hits with a text given, lisp_null() otherwise
 */
Lisp l_projectSearch(Lisp args, LispError *e, LispContext ctx) {
  (void)e;
  (void)ctx;
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_STRING)
    return lisp_make_int(projectSearchRun(lisp_string(lisp_car(args)), NULL));
  projectSearchPrompt();
  return lisp_null();
}

/**
 * @brief Lisp function: the lines of the project holding a text, as data
 * @details (project-grep "text" [root [max]]) — a list of ("path" line
 * "text"), path absolute and line 1-based, searched like project-search
 * (literally; git grep in a repository) but shown nowhere: *search* keeps
 * its results. `root` #f or "": the current project. `max` caps the hits.
 * @return Lisp list, empty when nothing matched
 */
Lisp l_projectGrep(Lisp args, LispError *e, LispContext ctx) {
  const char *pattern;
  const char *root = NULL;
  int max = -1;
  ProjectGrepHit *hits;
  Lisp result = lisp_null();
  Lisp entry;
  int n;
  int i;
  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  pattern = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  if (lisp_is_pair(args)) {
    if (lisp_type(lisp_car(args)) == LISP_STRING)
      root = lisp_string(lisp_car(args));
    args = lisp_cdr(args);
  }
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_INT)
    max = (int)lisp_int(lisp_car(args));
  n = projectGrep(pattern, root, max, &hits);
  for (i = n - 1; i >= 0; i--) {
    entry = lisp_cons(lisp_make_string2(hits[i].text, ctx), lisp_null(), ctx);
    entry = lisp_cons(lisp_make_int(hits[i].line), entry, ctx);
    entry = lisp_cons(lisp_make_string2(hits[i].abs_path, ctx), entry, ctx);
    result = lisp_cons(entry, result, ctx);
  }
  if (n > 0)
    projectGrepFree(hits, n);
  return result;
}

/**
 * @brief Lisp function: query-replace in the current buffer
 * @details (query-replace) prompts for the text and its replacement, then
 * asks at each match from the cursor on. See replace.c.
 * @return lisp_null()
 */
Lisp l_queryReplace(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  queryReplacePrompt();
  return lisp_null();
}

/**
 * @brief Lisp function: query-replace across the project
 * @details (project-query-replace) — same, over every file project-search
 * would find the text in. Buffers are left unsaved. See replace.c.
 * @return lisp_null()
 */
Lisp l_projectQueryReplace(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  projectQueryReplacePrompt();
  return lisp_null();
}

/**
 * @brief Lisp function to search the project for the word under the cursor
 * @details (project-search-word) — whole-word matches only, so "len" does
 * not find "length". Runs in the background in a git repository.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp l_projectSearchWord(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  projectSearchWord();
  return lisp_null();
}

/**
 * @brief Lisp function to jump to the search result under the cursor
 * @details (project-search-goto) — bound to ENTER under the "search"
 * prefix, which the results buffer activates when it gets focus. Opens
 * the hit's file in the other pane when the screen is split, keeping the
 * result list visible; in place otherwise.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp l_projectSearchGoto(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  projectSearchGotoCursor();
  return lisp_null();
}

/**
 * @brief Lisp function: scroll so the cursor's line sits at a given screen row
 * @details (editor-recenter [row]) — like Emacs' recenter: the cursor stays
 * on the same buffer position, only the active pane's view scrolls. With no
 * argument the line goes to the middle of the pane; a row >= 0 counts from
 * the top of the pane, a negative one from the bottom (-1 = last row). The
 * top of the buffer can't scroll past row 0, so a line near the start stays
 * wherever it naturally is. Pairs with editor-goto-line for "jump there and
 * show it in context".
 * @return lisp_null()
 */
Lisp l_editorRecenter(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf;
  int target;
  (void)e;
  (void)ctx;

  if (!active)
    return lisp_null();
  buf = bufferFindById(active->buffer_id);
  if (!buf || active->height < 1)
    return lisp_null();

  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_INT) {
    target = (int)lisp_int(lisp_car(args));
    if (target < 0)
      target += active->height;
  } else {
    target = active->height / 2;
  }
  if (target < 0)
    target = 0;
  if (target > active->height - 1)
    target = active->height - 1;
  if (target > buf->y)
    target = buf->y; // can't scroll above the first line

  // Both halves of editorScroll()'s invariant (buf->y == cursor_y +
  // y_offset) set together, so its per-frame fixup has nothing to undo.
  active->y_offset = foldVisibleOffset(buf, buf->y, -target);
  active->cursor_y = foldVisibleBetween(buf, active->y_offset, buf->y);
  return lisp_null();
}

// The active pane's buffer if it can have folds: a file. The rows of the others are rewritten under them.
static struct buffer_t *foldActiveBuffer(void) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = active ? bufferFindById(active->buffer_id) : NULL;
  if (!buf || buf->type != FILE_BUFF || buf->numrows == 0)
    return NULL;
  return buf;
}

// Puts the cursors on `buf` that a fold has just hidden on its header: this pane's, and the ones the other
// panes keep (going to such a pane would open the fold again).
static void foldMoveCursors(struct buffer_t *buf) {
  EditorPane *pane;
  int i;
  buf->y = foldVisibleHeader(buf, buf->y);
  if (buf->x > buf->row[buf->y].size)
    buf->x = buf->row[buf->y].size;
  for (i = 0; i < E.layout.num_panes; i++) {
    pane = &E.layout.panes[i];
    if (pane->saved_buffer_id != buf->buffer_id || pane->saved_y >= buf->numrows)
      continue;
    pane->saved_y = foldVisibleHeader(buf, pane->saved_y);
    if (pane->saved_x > buf->row[pane->saved_y].size)
      pane->saved_x = buf->row[pane->saved_y].size;
  }
}

// Collapses the block at the cursor and moves the cursor to its header.
static int foldCloseAtCursor(struct buffer_t *buf) {
  int start;
  int end;
  if (foldCollapsedEnd(buf, buf->y) >= 0)
    return 0;
  if (!foldRangeAt(buf, buf->y, E.constantes.TAB_LENGTH, &start, &end))
    return -1;
  foldCollapse(buf, start, end);
  buf->y = start; // from the closing line too
  foldMoveCursors(buf);
  return 1;
}

/**
 * @brief Lisp functions: code folding (see buffer/fold.h)
 * @details (fold-toggle) opens the collapsed fold on the cursor's line, or collapses the indented block
 * the cursor is in (the cursor goes to its first line). (fold-close) and (fold-open) do one half each,
 * (fold-all) collapses every block of the buffer and (fold-open-all) opens them all again.
 * @return lisp_null()
 */
Lisp l_foldToggle(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = foldActiveBuffer();
  (void)args;
  (void)e;
  (void)ctx;
  if (!buf)
    return lisp_null();
  if (foldExpand(buf, buf->y))
    return lisp_null();
  if (foldCloseAtCursor(buf) < 0)
    editorSetStatusMessage("Nothing to fold here");
  return lisp_null();
}

Lisp l_foldClose(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = foldActiveBuffer();
  int closed;
  (void)args;
  (void)e;
  (void)ctx;
  if (!buf)
    return lisp_null();
  closed = foldCloseAtCursor(buf);
  if (closed <= 0)
    editorSetStatusMessage(closed < 0 ? "Nothing to fold here" : "Already folded");
  return lisp_null();
}

Lisp l_foldOpen(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = foldActiveBuffer();
  (void)args;
  (void)e;
  (void)ctx;
  if (buf && !foldExpand(buf, buf->y))
    editorSetStatusMessage("No fold here");
  return lisp_null();
}

Lisp l_foldAll(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = foldActiveBuffer();
  int count;
  (void)args;
  (void)e;
  (void)ctx;
  if (!buf)
    return lisp_null();
  foldExpandAll(buf);
  count = foldCollapseAll(buf, E.constantes.TAB_LENGTH);
  foldMoveCursors(buf);
  if (count == 0)
    editorSetStatusMessage("Nothing to fold in this buffer");
  return lisp_null();
}

Lisp l_foldOpenAll(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = foldActiveBuffer();
  (void)args;
  (void)e;
  (void)ctx;
  if (buf)
    foldExpandAll(buf);
  return lisp_null();
}

/**
 * @brief Lisp functions: the active pane's size in text rows / columns
 * @details (pane-height) / (pane-width) — the area text is drawn in: the
 * status bar and message line aren't counted, the line-number gutter is
 * (it's inside the pane). Read them when you need them rather than caching
 * them — splits and terminal resizes change them at any time.
 * @return Lisp int
 */
Lisp l_paneHeight(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_int(active ? active->height : 0);
}

Lisp l_paneWidth(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_int(active ? active->width : 0);
}

/**
 * @brief Lisp function: scroll the active pane's view
 * @details (editor-scroll-view lines) — negative scrolls up. The cursor
 * keeps its place unless it would leave the pane, then it rides along on
 * the first/last line shown. What the mouse wheel does by default (3 lines
 * a notch), for binding "WHEEL-UP"/"WHEEL-DOWN" to something else.
 * @return lisp_null()
 */
Lisp l_editorScrollView(Lisp args, LispError *e, LispContext ctx) {
  (void)e;
  (void)ctx;
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_INT)
    editorScrollView((int)lisp_int(lisp_car(args)));
  return lisp_null();
}

/**
 * @brief Lisp functions: act where the last mouse report was
 * @details (mouse-focus-pane) gives focus to the pane under the pointer,
 * #f if it wasn't over one (a divider, the status bar). (mouse-set-cursor)
 * also moves the cursor to the character clicked — the default for
 * "MOUSE-LEFT". (mouse-position) is (row . col), 0-based screen cells.
 */
Lisp l_mouseFocusPane(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  return editorMouseFocusPane() ? lisp_true() : lisp_false();
}

Lisp l_mouseSetCursor(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  editorMouseSetCursor();
  return lisp_null();
}

/**
 * @brief Lisp functions of the jump list (see jumplist.h)
 * @details (jump-push) records the cursor's place, as an LSP jump does before it moves; (jump-back) ALT-a goes
 * back to where the last jump started, (jump-forward) ALT-z returns. Packages that move the cursor far (a
 * search, an outline) can call jump-push first to make the move undoable.
 * @return lisp_null()
 */
Lisp l_jumpPush(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  jumpPush();
  return lisp_null();
}

Lisp l_jumpBack(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  jumpBack();
  return lisp_null();
}

Lisp l_jumpForward(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  jumpForward();
  return lisp_null();
}

Lisp l_mousePosition(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  return lisp_cons(lisp_make_int(E.mouse_row), lisp_make_int(E.mouse_col), ctx);
}

Lisp editorGetPaneWitdh(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active = splitScreenGetActivePane();
  return lisp_make_int(active->width);
}

Lisp editorGetPaneHeight(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active = splitScreenGetActivePane();
  return lisp_make_int(active->height);
}

/**
 * @brief Defines this file's builtins in the Lisp environment.
 * @details Called by initBuiltins() (init.c); the name each builtin has in Lisp is the first argument.
 */
void builtinsMoveRegisterBuiltins(void) {
  registerBuiltin("move-cursor", moveCursor);
  registerBuiltin("move-cursor-beg-line", moveCursorBeginLine);
  registerBuiltin("move-cursor-end-line", moveCursorEndLine);
  registerBuiltin("move-cursor-page-up", editorMoveCursorPageUp);
  registerBuiltin("move-cursor-page-down", editorMoveCursorPageDown);
  registerBuiltin("buffer-find", bufferFind_L);
  registerBuiltin("buffer-find-reverse", bufferFindReverse_L);
  registerBuiltin("buffer-find-word", bufferFindWord_L);
  registerBuiltin("buffer-find-word-reverse", bufferFindWordReverse_L);
  registerBuiltin("editor-move-cursor-beg-buffer", editorMoveBegBuffer);
  registerBuiltin("editor-move-cursor-end-buffer", editorMoveEndBuffer);
  registerBuiltin("editor-get-pane-width", editorGetPaneWitdh);
  registerBuiltin("editor-get-pane-height", editorGetPaneHeight);
  registerBuiltin("line-text", lineTextAt);
  registerBuiltin("cursor-row", cursorRowLisp);
  registerBuiltin("cursor-col", cursorColLisp);
  registerBuiltin("buffer-line-count", bufferLineCountLisp);
  registerBuiltin("buffer-filename", bufferFilenameLisp);
  registerBuiltin("editor-goto-line", editorGotoLine);
  registerBuiltin("jump-push", l_jumpPush);
  registerBuiltin("jump-back", l_jumpBack);
  registerBuiltin("jump-forward", l_jumpForward);
  registerBuiltin("project-search", l_projectSearch);
  registerBuiltin("project-grep", l_projectGrep);
  registerBuiltin("project-search-goto", l_projectSearchGoto);
  registerBuiltin("project-search-word", l_projectSearchWord);
  registerBuiltin("query-replace", l_queryReplace);
  registerBuiltin("project-query-replace", l_projectQueryReplace);
  registerBuiltin("editor-recenter", l_editorRecenter);
  registerBuiltin("pane-height", l_paneHeight);
  registerBuiltin("pane-width", l_paneWidth);
  registerBuiltin("editor-scroll-view", l_editorScrollView);
  registerBuiltin("fold-toggle", l_foldToggle);
  registerBuiltin("fold-close", l_foldClose);
  registerBuiltin("fold-open", l_foldOpen);
  registerBuiltin("fold-all", l_foldAll);
  registerBuiltin("fold-open-all", l_foldOpenAll);
  registerBuiltin("mouse-focus-pane", l_mouseFocusPane);
  registerBuiltin("mouse-set-cursor", l_mouseSetCursor);
  registerBuiltin("mouse-position", l_mousePosition);
}
