/**
 * @file builtins_edit.c
 * @brief Lisp builtins that change buffer text
 * @details Two kinds. The keystroke-level commands a key binding runs: insert a
 * character, a newline or a tab, delete, undo and redo, paste, the kill and
 * copy family and the mark and region (editor-insert-char, editor-paste,
 * editor-kill-region, ...). And the ones that read and change text directly:
 * until these, a package could only edit through the keystroke-level ones, one
 * character at a time. Positions are 0-based (row col), like cursor-row /
 * cursor-col / line-text; rows and columns past the end are clamped. Every
 * edit goes through bufferApplyTextEdit(): it is recorded for undo (one step
 * per call), marks the buffer modified and reaches the language server like
 * typing does. Read-only buffers are left alone.
 */

#include "builtins/builtins.h"
#include "buffer/buffer.h"
#include "buffer/snippet.h"
#include "core/data.h"
#include "base/galloc.h"
#include "ui/split_screen.h"
#include "buffer/syntax_highlighter.h"
#include "core/editor_op.h"
#include "base/project_files.h"
#include "base/utf8.h"

#include <string.h>
#include <stdlib.h>

extern EditorConfig E;

static struct buffer_t *activeBuffer(void) {
  const EditorPane *active = splitScreenGetActivePane();
  return active ? bufferFindById(active->buffer_id) : NULL;
}

/**
 * @brief The `index`-th argument as an int.
 * @return 1, or 0 (with *e set) when it's missing or not an integer.
 */
static int argInt(Lisp args, int index, int *out, LispError *e) {
  Lisp a = args;
  while (index-- > 0 && lisp_is_pair(a))
    a = lisp_cdr(a);
  if (!lisp_is_pair(a) || lisp_type(lisp_car(a)) != LISP_INT) {
    *e = LISP_ERROR_ARG_TYPE;
    return 0;
  }
  *out = (int)lisp_int(lisp_car(a));
  return 1;
}

static int argString(Lisp args, int index, const char **out, LispError *e) {
  Lisp a = args;
  while (index-- > 0 && lisp_is_pair(a))
    a = lisp_cdr(a);
  if (!lisp_is_pair(a) || lisp_type(lisp_car(a)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return 0;
  }
  *out = lisp_string(lisp_car(a));
  return 1;
}

/**
 * @brief Clamps (row, col) into `buf`.
 */
static void clampPosition(const struct buffer_t *buf, int *row, int *col) {
  if (buf->numrows == 0) {
    *row = 0;
    *col = 0;
    return;
  }
  if (*row < 0)
    *row = 0;
  if (*row >= buf->numrows)
    *row = buf->numrows - 1;
  if (*col < 0)
    *col = 0;
  if (*col > buf->row[*row].size)
    *col = buf->row[*row].size;
}

/**
 * @brief Puts (r1, c1)–(r2, c2) in document order.
 */
static void orderRange(int *r1, int *c1, int *r2, int *c2) {
  int t;
  if (*r1 > *r2 || (*r1 == *r2 && *c1 > *c2)) {
    t = *r1; *r1 = *r2; *r2 = t;
    t = *c1; *c1 = *c2; *c2 = t;
  }
}

static int editable(const struct buffer_t *buf) {
  return buf && buf->state != READ_ONLY && buf->type != TERMINAL_BUFF;
}

/**
 * @brief Replaces a range and leaves the cursor after the new text, as
 * one undo step.
 */
static void replaceRange(struct buffer_t *buf, int r1, int c1, int r2, int c2,
                         const char *text) {
  Utf8Char empty[1];
  if (buf->numrows == 0) {
    // bufferApplyTextEdit() works on existing rows.
    memset(empty, 0, sizeof(empty));
    bufferInsertRow(buf, 0, empty, 0);
  }
  clampPosition(buf, &r1, &c1);
  clampPosition(buf, &r2, &c2);
  orderRange(&r1, &c1, &r2, &c2);
  // A fresh group: the whole call undoes at once, and doesn't merge into
  // what was typed just before.
  buf->undo_group_open = 0;
  bufferApplyTextEdit(buf, r1, c1, r2, c2, text);
  buf->undo_group_open = 0;
  syntaxHighlighterInvalidateAfter(buf, r1 - 1);
}

/**
 * @brief (snippet-insert text) — inserts a snippet at the cursor: `$1`, `${2:name}`, `${3|a,b|}` and `$0` mark
 * the stops, TAB / SHIFT-TAB (or snippet-next / snippet-prev) move between them. See snippet.h.
 * @return #t if it was inserted.
 */
Lisp l_snippetInsert(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = activeBuffer();
  const char *text;
  (void)ctx;
  if (!argString(args, 0, &text, e))
    return lisp_null();
  if (!editable(buf))
    return lisp_make_bool(0);
  return lisp_make_bool(snippetInsert(buf, buf->y, buf->x, buf->y, buf->x, text));
}

/**
 * @brief (snippet-next) / (snippet-prev) — go to the next / previous stop of the snippet being filled in.
 * @return #t if the cursor moved, #f when no snippet is active or there is no such stop.
 */
Lisp l_snippetNext(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_bool(snippetNext(activeBuffer()));
}

Lisp l_snippetPrev(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_bool(snippetPrev(activeBuffer()));
}

/**
 * @brief (buffer-insert-string text) — inserts `text` (newlines allowed) at
 * the cursor of the current buffer; the cursor ends up after it.
 */
Lisp l_bufferInsertString(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = activeBuffer();
  const char *text;
  (void)ctx;
  if (!argString(args, 0, &text, e))
    return lisp_null();
  if (!editable(buf))
    return lisp_null();
  replaceRange(buf, buf->y, buf->x, buf->y, buf->x, text);
  return lisp_null();
}

/**
 * @brief (buffer-delete-range row1 col1 row2 col2) — deletes the text
 * between the two positions (either order); the cursor ends up there.
 */
Lisp l_bufferDeleteRange(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = activeBuffer();
  int r1, c1, r2, c2;
  (void)ctx;
  if (!argInt(args, 0, &r1, e) || !argInt(args, 1, &c1, e) ||
      !argInt(args, 2, &r2, e) || !argInt(args, 3, &c2, e))
    return lisp_null();
  if (!editable(buf) || buf->numrows == 0)
    return lisp_null();
  replaceRange(buf, r1, c1, r2, c2, "");
  return lisp_null();
}

/**
 * @brief (buffer-replace-range row1 col1 row2 col2 text) — replaces the
 * text between the two positions with `text`; the cursor ends up after it.
 */
Lisp l_bufferReplaceRange(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = activeBuffer();
  int r1, c1, r2, c2;
  const char *text;
  (void)ctx;
  if (!argInt(args, 0, &r1, e) || !argInt(args, 1, &c1, e) ||
      !argInt(args, 2, &r2, e) || !argInt(args, 3, &c2, e) ||
      !argString(args, 4, &text, e))
    return lisp_null();
  if (!editable(buf))
    return lisp_null();
  replaceRange(buf, r1, c1, r2, c2, text);
  return lisp_null();
}

/**
 * @brief (buffer-text) — the whole current buffer as one string, lines
 * joined with "\n"; (buffer-text row1 col1 row2 col2) — just that range.
 */
Lisp l_bufferText(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = activeBuffer();
  int r1 = 0, c1 = 0, r2, c2;
  char *text;
  Lisp result;
  if (!buf || buf->numrows == 0)
    return lisp_make_string2("", ctx);

  r2 = buf->numrows - 1;
  c2 = buf->row[r2].size;
  if (lisp_is_pair(args) &&
      (!argInt(args, 0, &r1, e) || !argInt(args, 1, &c1, e) ||
       !argInt(args, 2, &r2, e) || !argInt(args, 3, &c2, e)))
    return lisp_null();
  clampPosition(buf, &r1, &c1);
  clampPosition(buf, &r2, &c2);
  orderRange(&r1, &c1, &r2, &c2);

  text = bufferGetRegionText(buf, r1, c1, r2, c2);
  result = lisp_make_string2(text ? text : "", ctx);
  gfree(text);
  return result;
}

/**
 * @brief (set-cursor row col) — moves the cursor of the current buffer
 * (clamped to the text); the view follows on the next redraw.
 */
Lisp l_setCursor(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = activeBuffer();
  int row, col;
  (void)ctx;
  if (!argInt(args, 0, &row, e) || !argInt(args, 1, &col, e))
    return lisp_null();
  if (!buf)
    return lisp_null();
  clampPosition(buf, &row, &col);
  buf->y = row;
  buf->x = col;
  return lisp_null();
}

/**
 * @brief (region-bounds) — (row1 col1 row2 col2) of the selection, in
 * document order, or #f when no mark is set.
 */
Lisp l_regionBounds(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = activeBuffer();
  int r1, c1, r2, c2;
  (void)args;
  (void)e;
  if (!buf || !buf->mark_active)
    return lisp_make_bool(0);
  bufferRegionBounds(buf, &r1, &c1, &r2, &c2);
  return lisp_cons(lisp_make_int(r1),
                   lisp_cons(lisp_make_int(c1),
                             lisp_cons(lisp_make_int(r2),
                                       lisp_cons(lisp_make_int(c2),
                                                 lisp_null(), ctx),
                                       ctx),
                             ctx),
                   ctx);
}

/**
 * @brief (buffer-local-set name value) — stores `value` under the symbol
 * or string `name` for the current buffer only; (buffer-local name
 * [default]) reads it back, `default` (or #f) when unset. For packages
 * that keep per-buffer state (a mode, a cached path) without a global
 * table keyed by buffer id.
 */
Lisp l_bufferLocalSet(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = activeBuffer();
  Lisp name;
  Lisp value;
  Lisp p;
  if (!lisp_is_pair(args) || !lisp_is_pair(lisp_cdr(args))) {
    *e = LISP_ERROR_TOO_FEW_ARGS;
    return lisp_null();
  }
  name = lisp_car(args);
  value = lisp_car(lisp_cdr(args));
  if (lisp_type(name) == LISP_STRING)
    name = lisp_make_symbol(lisp_string(name), ctx);
  if (lisp_type(name) != LISP_SYMBOL) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  if (!buf)
    return lisp_null();

  // buf->locals is a collector root (lisp_gc.c), so it can live in C memory.
  for (p = buf->locals; lisp_is_pair(p); p = lisp_cdr(p))
    if (lisp_equal(lisp_car(lisp_car(p)), name)) {
      lisp_set_cdr(lisp_car(p), value);
      return value;
    }
  buf->locals = lisp_cons(lisp_cons(name, value, ctx), buf->locals, ctx);
  return value;
}

Lisp l_bufferLocal(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf = activeBuffer();
  Lisp name;
  Lisp p;
  Lisp fallback = lisp_make_bool(0);
  if (!lisp_is_pair(args)) {
    *e = LISP_ERROR_TOO_FEW_ARGS;
    return lisp_null();
  }
  name = lisp_car(args);
  if (lisp_is_pair(lisp_cdr(args)))
    fallback = lisp_car(lisp_cdr(args));
  if (lisp_type(name) == LISP_STRING)
    name = lisp_make_symbol(lisp_string(name), ctx);
  if (!buf)
    return fallback;
  for (p = buf->locals; lisp_is_pair(p); p = lisp_cdr(p))
    if (lisp_equal(lisp_car(lisp_car(p)), name))
      return lisp_cdr(lisp_car(p));
  return fallback;
}

/**
 * @brief Lisp function to insert a new line at cursor
 * @details Wrapper around editorInsertNewLine() for use in Lisp keybindings.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @see editorInsertNewLine()
 */
Lisp l_editorInsertNewLine(Lisp args, LispError *e, LispContext ctx) {
  bufferInsertNewLine();

  return lisp_null();
}

/**
 * @brief Lisp function to indent at the cursor
 * @details Inserts TAB_LENGTH spaces, or a tab where the file is indented
 * with tabs (bufferUsesTabs()).
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Uses E.constantes.TAB_LENGTH for indentation width
 */
Lisp l_editorInserTab(Lisp args, LispError *e, LispContext ctx) {
  const struct buffer_t *buf = bufferFindById(splitScreenGetActivePane()->buffer_id);
  Utf8Char space;
  int i;
  *space.character = ' ';
  space.length = 1;
  if (buf && bufferUsesTabs(buf)) {
    *space.character = '\t';
    bufferInsertChar(&space);
    return lisp_null();
  }
  for (i = 0; i < E.constantes.TAB_LENGTH; ++i) {
    bufferInsertChar(&space);
  }

  return lisp_null();
}

/**
 * @brief Lisp function to delete character before cursor
 * @details Wrapper around editorDelChar() for use in Lisp keybindings.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @see editorDelChar()
 */
Lisp deletePreviousChar(Lisp args, LispError *e, LispContext ctx) {
  bufferDelChar();
  return lisp_null();
}

/**
 * @brief Lisp function to undo the most recent edit (or coalesced run of
 * edits — see undoRecord() in buffer_undo.c) on the current buffer.
 * @return lisp_null()
 * @see bufferUndo()
 */
Lisp editorUndo(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *buf;
  (void)args;
  (void)e;
  (void)ctx;
  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (buf)
    bufferUndo(buf);
  return lisp_null();
}

/**
 * @brief Lisp function to redo the most recently undone edit on the
 * current buffer.
 * @return lisp_null()
 * @see bufferRedo()
 */
Lisp editorRedo(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *buf;
  (void)args;
  (void)e;
  (void)ctx;
  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (buf)
    bufferRedo(buf);
  return lisp_null();
}

/**
 * @brief Lisp function to insert a character
 * @details Extracts a character from Lisp string argument and inserts it at
 * cursor.
 * @param args Lisp list with one string argument
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Uses first character of the string argument
 */
Lisp editorPrintC(const Lisp args, LispError *e, LispContext ctx) {
  const char *src = lisp_string(lisp_car(args));
  Utf8Char ch;
  if (src && src[0]) {
    utf8CreateChar((const unsigned char *)src, &ch);
    bufferInsertChar(&ch);
  }
  return lisp_null();
}

/**
 * @brief Lisp function to paste the system clipboard at the cursor
 * @details Reads the clipboard via editorGetClipboard() (pbpaste/xclip)
 * and inserts it character-by-character, decoding each UTF-8 character
 * with utf8CreateChar(). A literal '\n' starts a new line via
 * bufferInsertNewLine() rather than being inserted as a raw character,
 * so multi-line clipboard content actually produces multiple lines.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @see editorGetClipboard()
 */
Lisp editorPaste(Lisp args, LispError *e, LispContext ctx) {
  char *text = editorGetClipboard();
  const unsigned char *p;
  Utf8Char ch;
  char *src;
  char *dst;
  const EditorPane *active;
  struct buffer_t *buf;
  if (!text)
    return lisp_null();

  // CRLF (Windows clipboards, copies from a browser) is one line break,
  // and so is a lone CR (classic Mac text).
  for (src = dst = text; *src; src++) {
    if (*src == '\r') {
      *dst++ = '\n';
      if (src[1] == '\n')
        src++;
    } else {
      *dst++ = *src;
    }
  }
  *dst = '\0';

  // One bulk insert, undone in one step. Terminal buffers keep the
  // per-key path (bufferInsertChar() decides what they accept).
  active = splitScreenGetActivePane();
  buf = active ? bufferFindById(active->buffer_id) : NULL;
  if (buf && buf->type != TERMINAL_BUFF) {
    bufferInsertText(buf, text);
    gfree(text);
    return lisp_null();
  }

  p = (const unsigned char *)text;
  while (*p) {
    if (*p == '\r') {
      // CRLF (Windows clipboards, copies from a browser) is one line break,
      // and so is a lone CR (classic Mac text).
      bufferInsertNewLine();
      p++;
      if (*p == '\n')
        p++;
    } else if (*p == '\n') {
      bufferInsertNewLine();
      p++;
    } else {
      p += utf8CreateChar(p, &ch);
      bufferInsertChar(&ch);
    }
  }

  gfree(text);
  return lisp_null();
}

/**
 * @brief Lisp function to cut from the cursor to end of line
 * @details Copies the cut text to the system clipboard first (via
 * editorSetClipboard()), then truncates the row at the cursor. A no-op
 * if the cursor is already at the end of the line.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @see editorCopyEndLine()
 */
Lisp editorCutEndLine(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buffer = bufferFindById(active->buffer_id);
  Row *row;
  int count;
  char *text;
  if (!buffer || buffer->y >= buffer->numrows)
    return lisp_null();

  row = &buffer->row[buffer->y];
  count = row->size - buffer->x;
  if (count <= 0)
    return lisp_null();

  text = (char *)utf8ToNString(&row->characters[buffer->x], count);
  editorSetClipboard(text, (int)strlen(text));
  gfree(text);

  // Goes through bufferDeleteRegion() (the same path region-kill and LSP
  // edits use) rather than truncating row->size directly, so this is
  // undoable — it used to bypass undo recording entirely.
  bufferDeleteRegion(buffer, buffer->y, buffer->x, buffer->y, row->size);
  buffer->b_has_changed = 1;

  return lisp_null();
}

/**
 * @brief Lisp function to copy from the cursor to end of line
 * @details Like editorCutEndLine() but non-destructive — copies to the
 * system clipboard without deleting anything.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @see editorCutEndLine()
 */
Lisp editorCopyEndLine(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buffer = bufferFindById(active->buffer_id);
  Row *row;
  int count;
  char *text;
  if (!buffer || buffer->y >= buffer->numrows)
    return lisp_null();

  row = &buffer->row[buffer->y];
  count = row->size - buffer->x;
  if (count <= 0)
    return lisp_null();

  text = (char *)utf8ToNString(&row->characters[buffer->x], count);
  editorSetClipboard(text, (int)strlen(text));
  gfree(text);

  return lisp_null();
}

/**
 * @brief Lisp function to set (or clear) the mark at the cursor.
 * @details Emacs-style: the region is whatever's between the mark and the
 * cursor ("point"), recomputed live as the cursor moves — see
 * rowSelectionRange() in output.c for the rendering side and
 * bufferRegionBounds() for how the two get normalized into document order.
 * Calling this again while already active clears the mark instead of
 * moving it, so it also serves as "cancel selection".
 * @return lisp_null()
 */
Lisp editorSetMark(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *buf;
  (void)args;
  (void)e;
  (void)ctx;
  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf)
    return lisp_null();

  if (buf->mark_active) {
    buf->mark_active = 0;
    editorSetStatusMessage("Mark cleared");
  } else {
    buf->mark_active = 1;
    buf->mark_x = buf->x;
    buf->mark_y = buf->y;
    editorSetStatusMessage("Mark set");
  }
  return lisp_null();
}

/**
 * @brief Lisp function to cut the active region to the clipboard.
 * @details No-op with a status message if no mark is active. Clears the
 * mark afterward, same as real Emacs' C-w.
 * @return lisp_null()
 * @see editorSetMark(), editorCopyRegion()
 */
Lisp editorKillRegion(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *buf;
  int sr;
  int sc;
  int er;
  int ec;
  (void)args;
  (void)e;
  (void)ctx;
  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf || !buf->mark_active) {
    editorSetStatusMessage("No region (CTRL-x m to set the mark first)");
    return lisp_null();
  }

  bufferRegionBounds(buf, &sr, &sc, &er, &ec);
  bufferDeleteRegion(buf, sr, sc, er, ec);
  buf->mark_active = 0;
  buf->b_has_changed = 1;
  return lisp_null();
}

/**
 * @brief Lisp function to cut the active region to the clipboard.
 * @details No-op with a status message if no mark is active. Clears the
 * mark afterward, same as real Emacs' C-w.
 * @return lisp_null()
 * @see editorSetMark(), editorCopyRegion()
 */
Lisp editorCutRegion(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *buf;
  int sr;
  int sc;
  int er;
  int ec;
  char *text;
  (void)args;
  (void)e;
  (void)ctx;
  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf || !buf->mark_active) {
    editorSetStatusMessage("No region (CTRL-x m to set the mark first)");
    return lisp_null();
  }

  bufferRegionBounds(buf, &sr, &sc, &er, &ec);
  text = bufferGetRegionText(buf, sr, sc, er, ec);
  if (text) {
    editorSetClipboard(text, (int)strlen(text));
    gfree(text);
  }
  bufferDeleteRegion(buf, sr, sc, er, ec);
  buf->mark_active = 0;
  buf->b_has_changed = 1;
  return lisp_null();
}

/**
 * @brief Lisp function to copy the active region to the clipboard without
 * deleting it. No-op with a status message if no mark is active. Clears
 * the mark afterward, same as real Emacs' M-w.
 * @return lisp_null()
 * @see editorSetMark(), editorKillRegion()
 */
Lisp editorCopyRegion(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *buf;
  int sr;
  int sc;
  int er;
  int ec;
  char *text;
  (void)args;
  (void)e;
  (void)ctx;
  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf || !buf->mark_active) {
    editorSetStatusMessage("No region (CTRL-x m to set the mark first)");
    return lisp_null();
  }

  bufferRegionBounds(buf, &sr, &sc, &er, &ec);
  text = bufferGetRegionText(buf, sr, sc, er, ec);
  if (text) {
    editorSetClipboard(text, (int)strlen(text));
    gfree(text);
  }
  buf->mark_active = 0;
  return lisp_null();
}

/**
 * @brief Defines this file's builtins in the Lisp environment.
 * @details Called by initBuiltins() (init.c); the name each builtin has in Lisp is the first argument.
 */
void builtinsEditRegisterBuiltins(void) {
  registerBuiltin("editor-insert-new-line", l_editorInsertNewLine);
  registerBuiltin("editor-delete-previous-char", deletePreviousChar);
  registerBuiltin("editor-insert-char", editorPrintC);
  registerBuiltin("editor-insert-tab", l_editorInserTab);
  registerBuiltin("editor-paste", editorPaste);
  registerBuiltin("editor-cut-end-line", editorCutEndLine);
  registerBuiltin("editor-undo", editorUndo);
  registerBuiltin("editor-redo", editorRedo);
  registerBuiltin("editor-set-mark", editorSetMark);
  registerBuiltin("editor-kill-region", editorKillRegion);
  registerBuiltin("editor-cut-region", editorCutRegion);
  registerBuiltin("editor-copy-region", editorCopyRegion);
  registerBuiltin("buffer-insert-string", l_bufferInsertString);
  registerBuiltin("buffer-delete-range", l_bufferDeleteRange);
  registerBuiltin("buffer-replace-range", l_bufferReplaceRange);
  registerBuiltin("buffer-text", l_bufferText);
  registerBuiltin("set-cursor", l_setCursor);
  registerBuiltin("region-bounds", l_regionBounds);
  registerBuiltin("snippet-insert", l_snippetInsert);
  registerBuiltin("snippet-next", l_snippetNext);
  registerBuiltin("snippet-prev", l_snippetPrev);
  registerBuiltin("buffer-local-set", l_bufferLocalSet);
  registerBuiltin("buffer-local", l_bufferLocal);
  registerBuiltin("editor-copy-end-line", editorCopyEndLine);
}
