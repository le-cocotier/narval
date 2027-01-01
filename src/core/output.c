/**
 * @file output.c
 * @brief Screen rendering and output module for the Narval text editor
 * @details Handles all screen updates, cursor positioning, status bar
 * rendering, and display synchronization using ANSI escape sequences
 */

#include "core/output.h"
#include "core/terminal.h"
#include "base/galloc.h"
#include "base/append_buffer.h"
#include "buffer/buffer.h"
#include "buffer/fold.h"
#include "core/data.h"
#include "base/define.h"
#include "core/editor_op.h"
#include "dap/debug_ui.h"
#include "lsp/lsp_highlight.h"
#include "lsp/lsp_ui.h"
#include "ui/buffer_switcher.h"
#include "ui/status_bar.h"
#include "core/color.h"
#include "ui/file_finder.h"
#include "ui/list_popup.h"
#include "ui/which_key.h"
#include "term/screen_diff.h"
#include "ui/split_screen.h"
#include "project/compile.h"
#include "buffer/syntax_highlighter.h"
#include "term/term_render.h"
#include "base/utf8.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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
 * @brief Width in columns of the line-number gutter for `buf`, including
 * its trailing space, or 0 when line numbers are off / not applicable.
 * @details Sized to the buffer's actual line count so a 12000-line file
 * gets 5 digits and a short one doesn't waste columns, with a floor of
 * LINE_NUMBER_MIN_WIDTH so the text doesn't visibly shift left/right as a
 * file grows past a power of ten. Only FILE_BUFFs get numbers: a terminal
 * pane's rows are a PTY's screen, not a document, and an explorer sidebar
 * is a menu.
 */
int editorLineNumberWidth(const struct buffer_t *buf) {
  int digits;
  int n;
  if (!buf || !E.constantes.LINE_NUMBERS || buf->type != FILE_BUFF)
    return 0;

  digits = 1;
  for (n = buf->numrows > 0 ? buf->numrows : 1; n >= 10; n /= 10)
    digits++;
  if (digits < LINE_NUMBER_MIN_WIDTH)
    digits = LINE_NUMBER_MIN_WIDTH;
  return digits + 1; // + a space separating numbers from the marker/text
}

/**
 * @brief Total width reserved to the left of a pane's text: line numbers
 * plus the diagnostic/git marker column.
 * @details Single source of truth for the whole gutter. Drawing, scrolling
 * and cursor placement each used to recompute "has_gutter ? GUTTER_WIDTH : 0"
 * independently, so any new gutter element had to be added in lockstep in
 * several files or the cursor would sit a few columns off the text.
 */
int editorGutterWidth(const struct buffer_t *buf) {
  int marker;
  if (!buf)
    return 0;
  marker = (buf->type == FILE_BUFF &&
            (E.constantes.LSP || buf->git_available || debugUiWantsGutter(buf)))
                   ? GUTTER_WIDTH : 0;
  return editorLineNumberWidth(buf) + marker;
}

/**
 * @brief If buf's mark is active and this row overlaps the mark..point
 * region, fills in `from` and `to` with the row's selected character-column
 * range (in the row's own coordinates, not yet adjusted for horizontal
 * scroll) and `extends_past_eol` with whether the selection continues onto
 * the next row (so the line's trailing padding should be highlighted too).
 * @return 1 if this row has a (possibly empty) selection range, 0 if the
 * mark isn't active or this row is outside the region entirely.
 */
static int rowSelectionRange(const struct buffer_t *buf, const int file_row,
                             int *from, int *to, int *extends_past_eol) {
  int sr;
  int sc;
  int er;
  int ec;
  int before;
  if (!buf->mark_active)
    return 0;

  before = (buf->mark_y < buf->y) ||
               (buf->mark_y == buf->y && buf->mark_x <= buf->x);
  if (before) {
    sr = buf->mark_y; sc = buf->mark_x;
    er = buf->y; ec = buf->x;
  } else {
    sr = buf->y; sc = buf->x;
    er = buf->mark_y; ec = buf->mark_x;
  }
  if (file_row < sr || file_row > er || (sr == er && sc == ec))
    return 0;

  *from = (file_row == sr) ? sc : 0;
  *to = (file_row == er) ? ec : buf->row[file_row].size;
  *extends_past_eol = (file_row < er);
  return 1;
}

/**
 * @brief Wraps visible columns [vis_from, vis_to) of an already-rendered
 * row string (which may itself contain syntax-highlighting ANSI SGR codes)
 * in reverse video, to show a selection. Escape sequences are copied
 * through untouched and don't count as columns, so this composes safely
 * with highlight_line()'s own color codes. Caller must gfree() the result.
 * @param rendered The already-rendered row string to wrap in reverse video
 * @param rendered_len Length of `rendered`, in bytes
 * @param vis_from First visible column to start reverse video at
 * @param vis_to -1 means "to the end of the rendered content".
 * @param out_len Out-param: length of the returned string, in bytes
 */
static char *applySelectionHighlight(const char *rendered, int rendered_len,
                                     int vis_from, int vis_to, int *out_len) {
  size_t cap = (size_t) rendered_len + 32;
  char *out = galloc(cap);
  size_t out_pos = 0;
  int col = 0;
  int reversed = 0;
  int i = 0;
  int start;
  unsigned char lead;
  int clen;

  while (i < rendered_len) {
    if (out_pos + 16 > cap) { cap *= 2; out = grealloc(out, cap); }

    if ((unsigned char) rendered[i] == 0x1b) {
      start = i;
      i++;
      if (i < rendered_len && rendered[i] == '[') {
        i++;
        while (i < rendered_len && !(rendered[i] >= '@' && rendered[i] <= '~'))
          i++;
        if (i < rendered_len)
          i++; // consume the final byte
      }
      memcpy(out + out_pos, rendered + start, (size_t)(i - start));
      out_pos += (size_t)(i - start);
      continue;
    }

    if (!reversed && col == vis_from) {
      memcpy(out + out_pos, "\x1b[7m", 4);
      out_pos += 4;
      reversed = 1;
    }
    if (reversed && vis_to >= 0 && col == vis_to) {
      memcpy(out + out_pos, "\x1b[27m", 5);
      out_pos += 5;
      reversed = 0;
    }

    lead = (unsigned char) rendered[i];
    clen = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : (lead >= 0xC0) ? 2 : 1;
    if (i + clen > rendered_len) clen = 1;
    memcpy(out + out_pos, rendered + i, (size_t) clen);
    out_pos += (size_t) clen;
    i += clen;
    col++;
  }
  if (reversed) {
    if (out_pos + 5 > cap) { cap += 5; out = grealloc(out, cap); }
    memcpy(out + out_pos, "\x1b[27m", 5);
    out_pos += 5;
  }
  *out_len = (int) out_pos;
  return out;
}

/**
 * @brief The inlay hints of `file_row` that land in the drawn part of it:
 * for each, the rendered-character index it goes before (counted like
 * applySelectionHighlight() does: from the first character drawn, lead
 * padding included) and its label. Hints aren't drawn on a sticky row nor
 * on a row with a selection (whose reverse video they'd break up).
 * @return how many, at most `max`.
 */
static int rowInlayHints(const struct buffer_t *buf, const int file_row, const Utf8Span *span,
                         int *at, const char **labels, const int max) {
  const Row *row = &buf->row[file_row];
  const int visible = span->end - span->start + span->lead_pad;
  int n = 0;
  int i;
  int lo = 0;
  int hi;
  int col;
  if (!E.constantes.INLAY_HINTS || !buf->lsp_hints)
    return 0;
  // Sorted by line: the first hint at or after file_row, by bisection
  // (every row drawn used to walk the hints from the top of the file).
  hi = buf->lsp_hints_count;
  while (lo < hi) {
    i = lo + (hi - lo) / 2;
    if (buf->lsp_hints[i].line < file_row)
      lo = i + 1;
    else
      hi = i;
  }
  for (i = lo; i < buf->lsp_hints_count && n < max; i++) {
    if (buf->lsp_hints[i].line > file_row)
      break;
    col = buf->lsp_hints[i].col > row->size ? row->size : buf->lsp_hints[i].col;
    if (col < span->start || col - span->start + span->lead_pad > visible)
      continue;
    at[n] = col - span->start + span->lead_pad;
    labels[n] = buf->lsp_hints[i].label;
    n++;
  }
  return n;
}

/**
 * @brief Copies a rendered row, drawing each label before the character
 * its `at` names (in the comment color, italic), and stops once the row
 * takes `max_cols` columns.
 * @param x_offset The row's column `rendered` starts at: where its tabs stop
 * @param out_cols Out-param: the columns the result takes
 * @return The new row (galloc'd), *out_len bytes long
 */
static char *spliceInlayHints(const char *rendered, const int rendered_len, const int *at,
                              const char **labels, const int n, const int x_offset,
                              const int max_cols, int *out_len, int *out_cols) {
  struct abuf ab = ABUF_INIT;
  const char *last_sgr = NULL; // to restore after each hint
  int last_sgr_len = 0;
  int index = 0;
  int cols = 0;
  int text_col = x_offset; // cols, without the hints
  int next = 0;
  int i = 0;
  int start;
  int bytes;
  int w;
  char *out;
  Utf8Char c;

  while (cols < max_cols) {
    // Hints anchored here, before this character (or at the row's end).
    while (next < n && at[next] == index && cols < max_cols) {
      bytes = lspUiClipToColumns(labels[next], (int) strlen(labels[next]), max_cols - cols, &w);
      abAppend(&ab, E.theme.COLOR_COMMENT, (int) strlen(E.theme.COLOR_COMMENT));
      abAppend(&ab, "\x1b[3m", 4);
      abAppend(&ab, labels[next], bytes);
      abAppend(&ab, "\x1b[23m", 5);
      if (last_sgr)
        abAppend(&ab, last_sgr, last_sgr_len);
      else
        abAppend(&ab, E.theme.COLOR_DEFAULT, (int) strlen(E.theme.COLOR_DEFAULT));
      cols += w;
      next++;
    }
    if (i >= rendered_len || cols >= max_cols)
      break;

    if ((unsigned char) rendered[i] == 0x1b) {
      start = i++;
      if (i < rendered_len && rendered[i] == '[') {
        i++;
        while (i < rendered_len && !(rendered[i] >= '@' && rendered[i] <= '~'))
          i++;
        if (i < rendered_len)
          i++;
      }
      abAppend(&ab, rendered + start, i - start);
      last_sgr = rendered + start;
      last_sgr_len = i - start;
      continue;
    }

    utf8CreateChar((const unsigned char *) rendered + i, &c);
    bytes = c.length <= rendered_len - i ? c.length : 1;
    w = utf8IsTab(&c) ? utf8TabWidth(text_col) : utf8CharWidth(&c);
    if (cols + w > max_cols)
      break; // a wide character that no longer fits
    abAppend(&ab, rendered + i, bytes);
    i += bytes;
    cols += w;
    text_col += w;
    index++;
  }

  out = galloc((size_t) ab.len + 1);
  memcpy(out, ab.b, (size_t) ab.len);
  out[ab.len] = '\0';
  *out_len = ab.len;
  *out_cols = cols;
  abFree(&ab);
  return out;
}

/**
 * @brief Replaces the tabs of a row that is ready to be printed with the
 * spaces up to their tab stops.
 * @details Last of all, because everything drawn over a row (selection,
 * inlay hints, semantic colours) counts its characters, and a tab is one.
 * A tab's width depends on the column it has in the row's own text: the
 * hints put before it push it to the right, they don't resize it. Takes over
 * `rendered` (galloc'd) and returns the row to print.
 */
static char *expandRenderedTabs(char *rendered, int *len, const Row *row, const Utf8Span *span,
                                const int x_offset) {
  struct abuf ab = ABUF_INIT;
  const char *tab = memchr(rendered, '\t', (size_t) *len);
  const char *from = rendered;
  const char *end = rendered + *len;
  int col = x_offset + span->lead_pad;
  int at = span->start;
  int i;

  if (!tab)
    return rendered;
  for (; tab; tab = memchr(from, '\t', (size_t) (end - from))) {
    if (tab > from)
      abAppend(&ab, from, (int) (tab - from));
    // The row's tabs come in the same order as the rendered ones.
    while (at < span->end && !utf8IsTab(&row->characters[at]))
      col += utf8CharWidth(&row->characters[at++]);
    for (i = utf8TabWidth(col); i > 0; i--, col++)
      abAppend(&ab, " ", 1);
    at++;
    from = tab + 1;
  }
  abAppend(&ab, from, (int) (end - from));
  gfree(rendered);
  rendered = galloc((size_t) ab.len + 1);
  memcpy(rendered, ab.b, (size_t) ab.len);
  rendered[ab.len] = '\0';
  *len = ab.len;
  abFree(&ab);
  return rendered;
}

/**
 * @brief `row` as it is drawn: itself, or `shown` filled with a copy whose
 * control characters are the ones that picture them (utf8Printable()), to be
 * freed with gfree(shown->characters). Both have the same characters count.
 */
static const Row *printableRow(const Row *row, Row *shown) {
  int i;
  shown->characters = NULL;
  for (i = 0; i < row->size; i++)
    if (utf8IsNul(&row->characters[i]) ||
        (row->characters[i].length == 1 && !utf8IsTab(&row->characters[i]) &&
         (row->characters[i].character[0] < 0x20 || row->characters[i].character[0] == 0x7F)))
      break;
  if (i == row->size)
    return row;
  *shown = *row;
  shown->characters = galloc(((size_t) row->size + 1) * sizeof(Utf8Char));
  if (!shown->characters)
    return row;
  for (i = 0; i < row->size; i++)
    shown->characters[i] = utf8Printable(&row->characters[i]);
  END_OF_STRING(shown->characters[row->size]);
  return shown;
}

/**
 * @brief Renders a single pane with its buffer content
 */
/**
 * @brief Recomputes a pane's view when it has started showing a different
 * buffer.
 * @details Scroll offsets live on the pane, not the buffer, so without this
 * a buffer switched into a pane inherited the previous buffer's scroll
 * position: switching from line 1000 of a file to a short buffer left its
 * first rows scrolled out of sight above the cursor. On a change of buffer
 * the view is placed around the new buffer's own cursor instead: from the
 * top when the cursor fits on the first screen, otherwise centered (or, for
 * a terminal, bottom-aligned like the shell's own screen).
 * A no-op while the pane keeps showing the same buffer, so ordinary
 * scrolling (editorScroll()'s minimal adjustments) is untouched.
 */
static void paneFitShownBuffer(EditorPane *pane, const struct buffer_t *buf) {
  if (pane->shown_buffer_id == pane->buffer_id)
    return;
  pane->shown_buffer_id = pane->buffer_id;

  if (buf->y < pane->height)
    pane->y_offset = 0;                            // fits on the first screen
  else if (buf->type == TERMINAL_BUFF)
    pane->y_offset = buf->y - (pane->height - 1);  // a shell's screen: bottom-aligned
  else
    pane->y_offset = foldVisibleOffset(buf, buf->y, -(pane->height / 2)); // deep in a file: centered
  pane->cursor_y = buf->y - pane->y_offset;
  // Horizontal: start from column 0, editorScroll() walks right to the
  // cursor if it's off-screen.
  pane->x_offset = 0;
  pane->cursor_x = 0;
}

/**
 * @brief The rows sticky scroll pins atop `pane`: the first line of each
 * function / struct / ... the pane's top row is inside of but whose own
 * first line has scrolled out of sight, outermost first. Never so many
 * that they'd cover the cursor, or a third of the pane.
 * @return how many (0 without LSP symbols for the buffer)
 */
int editorPaneStickyRows(const EditorPane *pane, const struct buffer_t *buf, int *rows) {
  const LspSymbol *chain[STICKY_MAX];
  int n;
  int count = 0;
  int i;
  if (!E.constantes.STICKY_SCROLL || buf->type != FILE_BUFF || pane->y_offset <= 0)
    return 0;
  n = lspUiEnclosingSymbols(buf, pane->y_offset, chain, STICKY_MAX);
  for (i = 0; i < n; i++)
    if (chain[i]->line < pane->y_offset && chain[i]->line < buf->numrows)
      rows[count++] = chain[i]->line;
  if (pane->is_active && count > foldVisibleBetween(buf, pane->y_offset, buf->y))
    count = foldVisibleBetween(buf, pane->y_offset, buf->y);
  if (count > pane->height / 3)
    count = pane->height / 3;
  return count < 0 ? 0 : count;
}

/**
 * @brief Draws what the language server says about the names of a row over
 * the row as it is about to be printed (syntax colours, selection and inlay
 * hints in it): semantic tokens and the other uses of the word under the
 * cursor. Takes over `rendered` (galloc'd) and returns the row to print.
 * @param hint_at The rendered-character indexes the `hint_n` inlay hints went before
 */
static char *applyLspHighlights(const struct buffer_t *buf, const int file_row,
                                const Utf8Span *span, char *rendered, int *len,
                                const int *hint_at, const int hint_n, const char *row_bg,
                                const int selected, const int marks, LspRowOverlay *ov) {
  char *out;
  int out_len;
  if (!lspHighlightRowOverlay(buf, file_row, span->start, span->end, marks, ov))
    return rendered;
  out = lspHighlightApplyOverlay(rendered, *len, span->start, span->lead_pad, ov, hint_at,
                                 hint_n, row_bg, selected, &out_len);
  gfree(rendered);
  *len = out_len;
  return out;
}

/**
 * @brief Draws what a collapsed fold leaves of its rows after the header: "⋯ 12 lines".
 * @return the columns it used (0 when there is no room or the row is not a collapsed header)
 */
static int drawFoldMarker(struct abuf *ab, const int hidden, const int max_cols) {
  char text[48];
  int len;
  if (hidden <= 0)
    return 0;
  len = foldMarkerText(hidden, text, sizeof(text));
  if (len - 2 > max_cols) // the ⋯ is three bytes and one column
    return 0;
  abAppend(ab, E.theme.COLOR_COMMENT, (int) strlen(E.theme.COLOR_COMMENT));
  abAppend(ab, text, len);
  abAppend(ab, E.theme.COLOR_DEFAULT, (int) strlen(E.theme.COLOR_DEFAULT));
  return len - 2;
}

static void editorDrawPane(struct abuf *ab, EditorPane *pane) {
  const char *row_bg = E.theme.BACKGROUND_COLOR; // the current row's background
  int file_row;
  char pos_buf[32];
  int pos_len;
  int byte_len_to_print;
  char *highlighted;
  const struct buffer_t *buf;
  int has_gutter;
  int lineno_width;
  int gutter_width;
  int content_width;
  int y;
  int is_cursor_line;
  int i;
  char *lineno_color;
  char num_buf[24];
  int num_len;
  GitLineStatus git_status;
  int sel_from;
  int sel_to;
  int sel_extends;
  int has_selection;
  int vis_from;
  int vis_to;
  const LanguageSyntax *lang;
  int wrapped_len;
  char *wrapped;
  char *line;
  int line_len;
  int filled;
  Utf8Span span;
  const Row *row;
  Row shown;
  int sticky_rows[STICKY_MAX];
  int sticky_n;
  int is_sticky;
  int hint_at[64];
  const char *hint_labels[64];
  int hint_n;
  int hinted_len;
  int hinted_cols;
  char *hinted;
  const Diagnostic *diag;
  char *debug_path;
  LspRowOverlay overlay;
  int marks_shown;
  const char *row_tone;
  int walk_row;
  int last_plain = -1; // the last row drawn that was not a sticky one

  if (pane == NULL || pane->buffer_id < 0)
    return;

  buf = bufferFindById(pane->buffer_id);
  if (buf == NULL)
    return;
  paneFitShownBuffer(pane, buf);
  marks_shown = lspHighlightMarksShown(buf);

  // The diagnostic gutter only makes sense for real source files — drawing
  // it for a terminal pane would eat GUTTER_WIDTH columns the PTY was never
  // told to give up, misaligning its own line-wrapping. content_width is
  // what's actually left for text once the gutter (if any) is accounted for;
  // gutter + content_width always adds up to the pane's full on-screen span.
  debug_path = debugUiGutterPath(buf);
  has_gutter = buf->type == FILE_BUFF &&
               (E.constantes.LSP || buf->git_available || debug_path);
  lineno_width = editorLineNumberWidth(buf);
  gutter_width = editorGutterWidth(buf);
  content_width = pane->width - gutter_width;
  if (content_width < 0)
    content_width = 0;

  // Seed the syntax highlighter's cross-row block-comment state for
  // wherever this pane's scroll position actually starts, rather than
  // whatever comment_section was last left at by a previous pane or a
  // previous scroll position — see the comment_state fields on
  // struct buffer_t and commentStateAtRowStart()'s own doc comment.
  // The rows go down the pane in file order, skipping what a fold hides.
  walk_row = pane->y_offset;
  if (walk_row < buf->numrows)
    walk_row = foldVisibleHeader(buf, walk_row);
  syntaxHighlighterSeed(commentStateAtRowStart((struct buffer_t *) buf, walk_row));
  sticky_n = editorPaneStickyRows(pane, buf, sticky_rows);

  // Draw all pane
  for (y = 0; y < pane->height; y++) {
    // Sticky rows stand in for the first rows of the view; each is drawn
    // from its own place in the file, so the block-comment state is
    // re-seeded for it, and again where the ordinary rows resume.
    is_sticky = y < sticky_n;
    file_row = is_sticky ? sticky_rows[y] : walk_row;
    if (walk_row < buf->numrows)
      walk_row = foldNextVisible(buf, walk_row);
    else
      walk_row++;
    if (is_sticky || (sticky_n > 0 && y == sticky_n))
      syntaxHighlighterSeed(commentStateAtRowStart((struct buffer_t *) buf, file_row));
    else if (buf->fold_count > 0 && last_plain >= 0 && file_row != last_plain + 1 &&
             file_row < buf->numrows)
      // The rows a fold hides may open or close a block comment.
      syntaxHighlighterSeed(commentStateAtRowStart((struct buffer_t *) buf, file_row));
    if (!is_sticky)
      last_plain = file_row;
    is_cursor_line = (!is_sticky && pane->is_active && file_row == buf->y);

    // Set cursor at start of pane row
    pos_len = snprintf(pos_buf, sizeof(pos_buf), "\x1b[%d;%dH",
                       pane->origin_y + y + 1, pane->origin_x + 1);
    abAppend(ab, pos_buf, pos_len);

    // Apply background color (6 bytes for RGB format)
    abAppend(ab, E.theme.BACKGROUND_COLOR,
             (int)strlen(E.theme.BACKGROUND_COLOR));
    // ...and the theme's default foreground, so text drawn without its own
    // explicit color (the tilde below, and the whole plain-text branch
    // further down for anything that isn't a .c/.h file — the explorer
    // sidebar included) renders in a deliberate, theme-consistent color
    // instead of whatever was last left active by a previous row (line
    // numbers reset to the terminal's own default and never re-set an
    // explicit fg of their own; a syntax-highlighted C row leaves its
    // last token's color active). Harmless for highlight_line() output:
    // its very first byte is always one of its own color codes, which
    // simply overrides this immediately.
    abAppend(ab, E.theme.COLOR_DEFAULT, (int) strlen(E.theme.COLOR_DEFAULT));

    // pane line is out of buffer height
    if (file_row >= buf->numrows) {
      // Empty line - show tilde, but still reserve the gutter's columns so
      // the tilde lines up with where text starts on real lines above it
      for (i = 0; i < gutter_width; ++i)
        abAppend(ab, " ", 1);
      abAppend(ab, "~", 1);
      for (i = 0; i < content_width - 1; ++i) {
        abAppend(ab, " ", 1);
      }
    } else {
      if (lineno_width) {
        // The cursor's own line is highlighted (bold, undimmed) so the eye
        // can find it without hunting for the terminal cursor itself.
        //
        // Colors come from the theme rather than a hardcoded "\x1b[2;37m"/
        // "\x1b[1;37m" (dim/bold ANSI white): COLOR_COMMENT is already,
        // by every theme's own design, the muted/secondary tone relative
        // to COLOR_DEFAULT, which is exactly the dim/prominent pairing
        // this gutter wants — and unlike literal ANSI white, it can't end
        // up lighter than the background. It did: bold+white is rendered
        // bright/intense by most terminals, which on theme-light's
        // near-white background (250,251,252) made the cursor's own line
        // number — the one meant to stand out — the least visible thing
        // on screen.
        lineno_color = is_cursor_line ? E.theme.COLOR_DEFAULT : E.theme.COLOR_COMMENT;
        num_len = snprintf(num_buf, sizeof(num_buf), "%*d ",
                               lineno_width - 1, file_row + 1);
        if (is_cursor_line)
          abAppend(ab, "\x1b[1m", 4);
        abAppend(ab, lineno_color, (int) strlen(lineno_color));
        abAppend(ab, num_buf, num_len);
        abAppend(ab, "\x1b[0m", 4);
        abAppend(ab, E.theme.BACKGROUND_COLOR, (int) strlen(E.theme.BACKGROUND_COLOR));
        // The \x1b[0m above also clears the default-fg set at the top of
        // this row's render — re-set it before content starts, or every
        // non-.c/.h FILE_BUFF (the common case — .txt, .md, .lisp, ...)
        // renders its text in the terminal's own default color, not the
        // theme's, the moment line numbers are on (the default).
        abAppend(ab, E.theme.COLOR_DEFAULT, (int) strlen(E.theme.COLOR_DEFAULT));
      }
      if (has_gutter && !debugUiDrawGutter(ab, debug_path, file_row)) {
        git_status = (buf->git_lines && file_row < buf->git_lines_count)
                                        ? buf->git_lines[file_row] : GIT_LINE_NONE;
        lspUiDrawGutter(ab, &E.lsp_diagnostics, pane->buffer_id, file_row, git_status);
      }

      // Selection highlight — not applied to TERMINAL_BUFF (a live shell's
      // own escape sequences make wrapping unreliable, and "mark a region
      // in a PTY view" isn't a meaningful operation anyway).
      // x_offset and content_width are screen columns; span is the
      // characters that fit in them (wide characters take two columns).
      shown.characters = NULL;
      row = buf->type == TERMINAL_BUFF ? &buf->row[file_row]
                                       : printableRow(&buf->row[file_row], &shown);
      utf8VisibleSpan(row->characters, row->size, pane->x_offset, content_width, &span);

      sel_from = 0; sel_to = 0; sel_extends = 0;
      has_selection = buf->type != TERMINAL_BUFF && !is_sticky &&
                          rowSelectionRange(buf, file_row, &sel_from, &sel_to, &sel_extends);
      // applySelectionHighlight() counts rendered characters, so these are
      // relative to the first character drawn (after any lead padding).
      vis_from = 0; vis_to = -1;
      if (has_selection) {
        vis_from = sel_from - span.start + span.lead_pad;
        if (vis_from < 0) vis_from = 0;
        if (!sel_extends) {
          vis_to = sel_to - span.start + span.lead_pad;
          if (vis_to < 0) vis_to = 0;
        }
      }

      if (buf->type == TERMINAL_BUFF) {
        // Clipped to the pane, exactly like the file paths below: a
        // terminal row is as wide as the PTY was when the shell wrote it,
        // which stops matching the pane the moment the layout changes.
        highlighted = termRenderRow(&buf->row[file_row], &byte_len_to_print,
                                    pane->x_offset, content_width);
        abAppend(ab, highlighted, byte_len_to_print);
        gfree(highlighted);
      } else {
        hint_n = (has_selection || is_sticky)
                     ? 0
                     : rowInlayHints(buf, file_row, &span, hint_at, hint_labels, 64);
        // A sticky row gets the cursor line's background: it's not where
        // it is in the file, and should look apart from the rows below.
        // The line the debugger stopped on outranks both.
        if (!is_sticky && debug_path && debugUiIsCurrentLine(debug_path, file_row))
            row_bg = E.theme.DEBUG_LINE_BACKGROUND;
        else if (is_cursor_line || is_sticky)
            row_bg = E.theme.LINE_CURSOR_BACKGROUND;
        else
            row_bg = E.theme.BACKGROUND_COLOR;
        abAppend(ab, row_bg, (int) strlen(row_bg));
        // Extension-based lookup against whatever packages have actually
        // registered via (syntax-define-language ...), rather than a
        // hardcoded "does the filename end in c or h" check — the old
        // check also matched anything merely *ending* in those letters
        // (a file called "search" would have gone through the C
        // tokenizer), and gave C highlighting no matter what packages
        // were loaded. Now a buffer with no registered language for its
        // extension always falls through to plain text, C included.
        lang = syntaxLanguageForBuffer(buf);
        if (lang) {
          byte_len_to_print = 0;
          // Render line with syntax highlighting, constrain to pane width
          highlighted = highlight_line(row, &byte_len_to_print,
                                       pane->x_offset, content_width, lang);

          if (has_selection) {
            wrapped_len = 0;
            wrapped = applySelectionHighlight(highlighted, byte_len_to_print,
                                                    vis_from, vis_to, &wrapped_len);
            gfree(highlighted);
            highlighted = wrapped;
            byte_len_to_print = wrapped_len;
          }

          if (hint_n > 0) {
            hinted = spliceInlayHints(highlighted, byte_len_to_print, hint_at, hint_labels,
                                      hint_n, pane->x_offset, content_width,
                                      &hinted_len, &hinted_cols);
            gfree(highlighted);
            highlighted = hinted;
            byte_len_to_print = hinted_len;
            span.columns = hinted_cols;
          }
          highlighted = applyLspHighlights(buf, file_row, &span, highlighted, &byte_len_to_print,
                                           hint_at, hint_n, row_bg, has_selection,
                                           marks_shown && !is_sticky, &overlay);

          highlighted = expandRenderedTabs(highlighted, &byte_len_to_print, row, &span,
                                           pane->x_offset);

          // Print only up to pane width
          abAppend(ab, highlighted, byte_len_to_print);
          gfree(highlighted);
        } else {

          // Render basic line: the characters that fit between x_offset
          // and the pane's width, in columns. A row shorter than x_offset
          // gives an empty span.
          wrapped = (char *)utf8ToNString(&row->characters[span.start],
                                          span.end - span.start);
          line_len = (int) strlen(wrapped) + span.lead_pad;
          line = galloc((size_t) line_len + 1);
          memset(line, ' ', (size_t) span.lead_pad);
          memcpy(line + span.lead_pad, wrapped, strlen(wrapped) + 1);
          gfree(wrapped);

          if (has_selection) {
            wrapped_len = 0;
            wrapped = applySelectionHighlight(line, line_len, vis_from, vis_to, &wrapped_len);
            gfree(line);
            line = wrapped;
            line_len = wrapped_len;
          }
          if (hint_n > 0) {
            hinted = spliceInlayHints(line, line_len, hint_at, hint_labels, hint_n,
                                      pane->x_offset, content_width, &hinted_len, &hinted_cols);
            gfree(line);
            line = hinted;
            line_len = hinted_len;
            span.columns = hinted_cols;
          }
          line = applyLspHighlights(buf, file_row, &span, line, &line_len, hint_at, hint_n,
                                    row_bg, has_selection, marks_shown && !is_sticky, &overlay);
          line = expandRenderedTabs(line, &line_len, row, &span, pane->x_offset);
          // *compilation*: errors, warnings and notes in their own colours.
          row_tone = compileRowColor(buf, file_row);
          if (row_tone)
            abAppend(ab, row_tone, (int) strlen(row_tone));
          abAppend(ab, line, line_len);
          gfree(line);
          line = NULL;
        }
      }

      // Fill remaining space with background color to pane width — also in
      // reverse video if the selection continues past this line's content
      // (a whole line selected, including its line break).
      if (has_selection && sel_extends)
        abAppend(ab, "\x1b[7m", 4);
      // Start from how many columns the content actually filled.
      filled = span.columns;

      // After the line's text, when its end is in view (and not under a
      // selection running past it): its struct layout note, if shown, then
      // its diagnostic.
      if (buf->lsp_layout && buf->lsp_layout_seq == buf->edit_seq + 1 && !is_sticky &&
          !(has_selection && sel_extends) && span.end >= row->size) {
        for (i = 0; i < buf->lsp_layout_count; i++)
          if (buf->lsp_layout[i].line == file_row) {
            filled += lspUiDrawEolNote(ab, buf->lsp_layout[i].label, content_width - filled);
            break;
          }
      }
      // While the debugger is paused here: the values of the variables
      // the line names.
      if (debug_path && !is_sticky && !(has_selection && sel_extends) && span.end >= row->size)
        filled += debugUiDrawInlineValues(ab, debug_path, buf, file_row, content_width - filled);
      // Under a selection too: it says that the selection holds more rows.
      if (!is_sticky && span.end >= row->size)
        filled += drawFoldMarker(ab, foldHiddenCount(buf, file_row), content_width - filled);
      if (E.constantes.INLINE_DIAGNOSTICS && buf->type == FILE_BUFF && !is_sticky &&
          !(has_selection && sel_extends) && span.end >= row->size) {
        diag = lspUiWorstDiagnostic(&E.lsp_diagnostics, pane->buffer_id, file_row);
        if (diag)
          filled += lspUiDrawInlineDiagnostic(
              ab, diag, lspUiDiagnosticCount(&E.lsp_diagnostics, pane->buffer_id, file_row) - 1,
              row_bg, content_width - filled);
      }
      for (i = filled; i < content_width; i++) {
        abAppend(ab, " ", 1);
      }
      if (has_selection && sel_extends)
        abAppend(ab, "\x1b[27m", 5);
      gfree(shown.characters);
    }
  }
  gfree(debug_path);
}

/**
 * @brief Draws every pane, then the dividers between them.
 * @details Dividers are derived from the panes' own rectangles rather than
 * from a single global split mode, which is what lets the layout nest
 * arbitrarily: splitScreenSplitActive() always leaves one column (or row)
 * unclaimed between the two halves it makes, so any pane whose right edge
 * stops short of the screen has a gap there, and the same for its bottom
 * edge.
 *
 * The gaps are first marked on a grid, then each cell gets its box-drawing
 * character from which of its four neighbours are dividers too, so rules
 * meet in proper joints (├ ┤ ┬ ┴ ┼) instead of crossing or stopping short.
 * A cell that no pane claimed and that sits between dividers (where four
 * panes meet) is filled in as a joint. The rules around the active pane are
 * drawn in the theme's accent (keyword) color and the others in its
 * comment color, so the focused pane is visible at a glance.
 */
static void editorDrawAllPanes(struct abuf *ab) {
  const ScreenLayout *layout = splitScreenGetLayout();
  const EditorPane *active = splitScreenGetActivePane();
  const int rows = E.screenrows;
  const int cols = E.screencols;
  unsigned char *grid;
  const EditorPane *p;
  char pos_buf[32];
  const char *glyph;
  int i;
  int y;
  int x;
  int len;
  int up, down, left, right;
  int in_pane;
  int on_ring;
  int last_color = -1;

  for (i = 0; i < layout->num_panes; i++)
    editorDrawPane(ab, &layout->panes[i]);

  if (layout->num_panes < 2 || rows <= 0 || cols <= 0)
    return;
  grid = gcalloc((size_t)rows * (size_t)cols, 1);
  if (!grid)
    return;
#define DIV(yy, xx) ((yy) >= 0 && (yy) < rows && (xx) >= 0 && (xx) < cols && grid[(yy) * cols + (xx)])

  for (i = 0; i < layout->num_panes; i++) {
    p = &layout->panes[i];
    // The gap on this pane's right edge, and the one under it.
    if (p->origin_x + p->width < cols)
      for (y = p->origin_y; y < p->origin_y + p->height && y < rows; y++)
        if (y >= 0) grid[y * cols + p->origin_x + p->width] = 1;
    if (p->origin_y + p->height < rows)
      for (x = p->origin_x; x < p->origin_x + p->width && x < cols; x++)
        if (x >= 0) grid[(p->origin_y + p->height) * cols + x] = 1;
  }

  // Where four panes meet, the middle cell belongs to no pane's rule.
  for (y = 0; y < rows; y++) {
    for (x = 0; x < cols; x++) {
      if (grid[y * cols + x]) continue;
      if (!((DIV(y - 1, x) || DIV(y + 1, x)) && (DIV(y, x - 1) || DIV(y, x + 1))))
        continue;
      in_pane = 0;
      for (i = 0; i < layout->num_panes && !in_pane; i++) {
        p = &layout->panes[i];
        in_pane = x >= p->origin_x && x < p->origin_x + p->width &&
                  y >= p->origin_y && y < p->origin_y + p->height;
      }
      if (!in_pane) grid[y * cols + x] = 2;
    }
  }

  for (y = 0; y < rows; y++) {
    for (x = 0; x < cols; x++) {
      if (!grid[y * cols + x]) continue;
      up = DIV(y - 1, x);
      down = DIV(y + 1, x);
      left = DIV(y, x - 1);
      right = DIV(y, x + 1);
      glyph = (up && down && left && right) ? "┼"
            : (up && down && right)         ? "├"
            : (up && down && left)          ? "┤"
            : (left && right && down)       ? "┬"
            : (left && right && up)         ? "┴"
            : (down && right)               ? "┌"
            : (down && left)                ? "┐"
            : (up && right)                 ? "└"
            : (up && left)                  ? "┘"
            : (up || down)                  ? "│"
            : (left || right)               ? "─"
                                            : "│";
      // On the ring of cells just outside the active pane?
      on_ring = active &&
                x >= active->origin_x - 1 && x <= active->origin_x + active->width &&
                y >= active->origin_y - 1 && y <= active->origin_y + active->height;

      len = snprintf(pos_buf, sizeof(pos_buf), "\x1b[%d;%dH", y + 1, x + 1);
      abAppend(ab, pos_buf, len);
      if (on_ring != last_color) {
        abAppend(ab, "\x1b[0m", 4);
        abAppend(ab, E.theme.BACKGROUND_COLOR, (int)strlen(E.theme.BACKGROUND_COLOR));
        if (on_ring) {
          abAppend(ab, "\x1b[1m", 4);
          abAppend(ab, E.theme.COLOR_KEYWORD, (int)strlen(E.theme.COLOR_KEYWORD));
        } else {
          abAppend(ab, E.theme.COLOR_COMMENT, (int)strlen(E.theme.COLOR_COMMENT));
        }
        last_color = on_ring;
      }
      abAppend(ab, glyph, (int)strlen(glyph));
    }
  }
  abAppend(ab, "\x1b[0m", 4);
#undef DIV
  gfree(grid);
}

/**
 * @brief Updates scroll offsets to keep cursor visible on screen
 * @details Adjusts E.row_offset and E.col_offset to ensure the cursor remains
 * within the visible viewport. Also updates E.rx (rendered x-coordinate).
 * @note Updates global editor state E
 * @see editorRowCxToRx()
 */
void editorScroll() {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = bufferFindById(active->buffer_id);
  int usable_width;
  int column;

  // bufferFindById() returns NULL for an id that isn't in the list — a
  // pane still pointing at a closed buffer, or at -1 after a failed
  // bufferCreate(). The cursor-tracking loop below dereferences buf on
  // every iteration, so there's nothing to scroll toward without it.
  if (buf == NULL)
    return;
  paneFitShownBuffer(active, buf);

  // Same gutter accounting as editorDrawPane(): with the gutter reserving
  // GUTTER_WIDTH columns, only what's left is actually available before the
  // cursor needs to scroll right, or it would visually run past the pane.
  usable_width = active->width - editorGutterWidth(buf);
  if (usable_width < 1)
    usable_width = 1;

  // The pane scrolls in screen columns, not characters.
  column = buf->y < buf->numrows
               ? utf8ColumnOf(buf->row[buf->y].characters, buf->row[buf->y].size, buf->x)
               : buf->x;
  // Vertically: the cursor's row is on screen, `cursor_y` visible rows
  // below the top one (the rows a fold hides take no screen row), moving
  // the view as little as it takes. A cursor that landed on a hidden row
  // (a jump, a search, an edit) opens the folds hiding it.
  foldValidate(buf);
  foldReveal(buf, buf->y);
  if (active->y_offset >= buf->numrows)
    active->y_offset = buf->numrows > 0 ? buf->numrows - 1 : 0;
  if (buf->numrows > 0)
    active->y_offset = foldVisibleHeader(buf, active->y_offset);
  if (buf->y < active->y_offset) {
    active->y_offset = buf->y;
  } else if (active->height > 0 &&
             foldVisibleBetween(buf, active->y_offset, buf->y) > active->height - 1) {
    active->y_offset = foldVisibleOffset(buf, buf->y, -(active->height - 1));
  }
  active->cursor_y = foldVisibleBetween(buf, active->y_offset, buf->y);

  while (column != active->cursor_x + active->x_offset) {
    if (column < active->cursor_x + active->x_offset) {
      // LEFT
      if (active->cursor_x == 0 && active->x_offset) {
        active->x_offset--;
      } else {
        active->cursor_x--;
      }
    } else {
      // RIGHT
      if (column > active->cursor_x + active->x_offset) {
        if (active->cursor_x == usable_width - 1) {
          active->x_offset++;
        } else {
          active->cursor_x++;
        }
      }
    }
  }

  // A wide character on the last column would have its right half cut
  // off: scroll one more column so it's drawn whole.
  if (active->cursor_x == usable_width - 1 && usable_width > 1 &&
      buf->y < buf->numrows && buf->x < buf->row[buf->y].size &&
      utf8CharWidth(&buf->row[buf->y].characters[buf->x]) == 2) {
    active->x_offset++;
    active->cursor_x--;
  }
}

/**
 * @brief Renders the message bar below the status bar
 * @details Displays temporary status messages for a limited time (5 seconds).
 * Only displays message if within time window and within screen width.
 * @param ab Pointer to append buffer structure for accumulating output
 * @note Messages are set by editorSetStatusMessage()
 */
void editorDrawMessageBar(struct abuf *ab) {
  char *status = (char *) utf8ToString(E.status_msg);
  int msg_len = (int)strlen(status);

  // Same reasoning as the status bar: place it, don't inherit a position.
  char pos[32];
  int pos_len = snprintf(pos, sizeof(pos), "\x1b[%d;1H", E.screenrows + 2);
  const Utf8Char *c;
  int bytes;
  int cols;
  int width;
  abAppend(ab, pos, pos_len);

  abAppend(ab, ERASE_END_LINE, 3);
  if (msg_len && time(NULL) - E.status_msg_time < 5) {
    // Clip to the screen width (in cells, not bytes or characters): this is
    // the terminal's last row, so a longer message — a long path, say —
    // wraps and scrolls the whole screen up a line until the next full
    // redraw. An emoji takes two cells, an accent's combining mark none.
    bytes = 0; cols = 0;
    for (c = E.status_msg; *c->character; c++) {
      width = utf8CharWidth(c);
      if (cols + width > E.screencols - 1)
        break;
      cols += width;
      bytes += c->length;
    }
    if (bytes > msg_len)
      bytes = msg_len;
    abAppend(ab, status, bytes);
  }
  gfree(status);
}

/**
 * @brief Performs complete screen refresh and buffer synchronization
 * @details Clears screen, redraws all visible content (rows, status bar,
 * message bar), positions cursor, and writes accumulated buffer to stdout. This
 * is the main rendering function called each frame.
 * @note Updates global editor state E (via editorScroll())
 * @see editorDrawRows()
 * @see editorDrawStatusBar()
 * @see editorDrawMessageBar()
 */

// ── Frame de-duplication ────────────────────────────────────────────────────
//
// editorRunLoop() calls this unconditionally on every ~50ms tick — needed so
// time-driven UI (the which-key delay, the 5s status-message timeout) keeps
// working without a keypress — but that means a totally static screen (user
// reading, not typing) was being sent an identical, full-screen repaint
// roughly 19 times a second, hiding and re-showing the cursor every single
// time. That's what actually produced the flicker: many terminals (tmux
// especially) visibly blink the hardware cursor on every hide/show pair even
// when nothing underneath moved. Caching the last frame written and skipping
// the write() when the new one is byte-for-byte identical (same content,
// same cursor position) fixes it without touching the redraw cadence itself.
// Lives for the whole session; editorFreeScreenCache() releases it at exit.
// In daemon mode each client window has its own: editorSwapScreenCache()
// trades this one for the one a client kept while another was drawn.
static ScreenCache g_prev = {NULL, 0, 0, NULL};

static int screenFrameChanged(const char *buf, int len) {
  if (len != g_prev.len) return 1;
  return len > 0 && memcmp(buf, g_prev.frame, (size_t) len) != 0;
}

static void screenFrameCache(const char *buf, int len) {
  char *grown;
  if (len > g_prev.cap) {
    grown = grealloc(g_prev.frame, (size_t) len);
    if (!grown) return; // best-effort: next frame just always looks "changed"
    g_prev.frame = grown;
    g_prev.cap = len;
  }
  memcpy(g_prev.frame, buf, (size_t) len);
  g_prev.len = len;
}

void editorFreeScreenCache(void) {
  screenDiffFree();
  gfree(g_prev.frame);
  g_prev.frame = NULL;
  g_prev.len = 0;
  g_prev.cap = 0;
}

void editorSwapScreenCache(ScreenCache *other) {
  char *frame = g_prev.frame;
  const int len = g_prev.len;
  const int cap = g_prev.cap;
  g_prev.frame = other->frame;
  g_prev.len = other->len;
  g_prev.cap = other->cap;
  other->frame = frame;
  other->len = len;
  other->cap = cap;
  screenDiffSwap(&other->diff);
}

/**
 * @brief Columns the inlay hints drawn before the cursor push it right by,
 * on the cursor's row of the active pane — the same hints editorDrawPane()
 * draws there.
 */
static int cursorInlayHintShift(const EditorPane *pane, const struct buffer_t *buf) {
  int at[64];
  const char *labels[64];
  Utf8Span span;
  int sel_from;
  int sel_to;
  int sel_extends;
  int n;
  int i;
  int w;
  int shift = 0;
  const int cursor_at = buf->x;
  int content_width;
  if (!buf->lsp_hints || buf->type != FILE_BUFF || buf->y >= buf->numrows)
    return 0;
  if (rowSelectionRange(buf, buf->y, &sel_from, &sel_to, &sel_extends))
    return 0;
  content_width = pane->width - editorGutterWidth(buf);
  utf8VisibleSpan(buf->row[buf->y].characters, buf->row[buf->y].size, pane->x_offset,
                  content_width, &span);
  n = rowInlayHints(buf, buf->y, &span, at, labels, 64);
  for (i = 0; i < n; i++) {
    // A hint goes before its character: the cursor on that character
    // sits after it.
    if (at[i] > cursor_at - span.start + span.lead_pad)
      break;
    lspUiClipToColumns(labels[i], (int) strlen(labels[i]), content_width, &w);
    shift += w;
  }
  return shift;
}

void editorRefreshScreen() {
  struct abuf ab = ABUF_INIT;
  char buf[32];
  EditorPane *active;
  struct buffer_t *buffer;
  const char *diag;
  char single_line[512];
  int i;
  int cursor_x;

  abAppend(&ab, HIDE_CURSOR, 6);
  abAppend(&ab, CURSOR_TOP_LEFT, 3);
  abAppend(&ab, E.theme.BACKGROUND_COLOR,
           (int)strlen(E.theme.BACKGROUND_COLOR));

  splitScreenSyncCursor();
  editorScroll();

  active = splitScreenGetActivePane();
  buffer = bufferFindById(active->buffer_id);

  editorDrawAllPanes(&ab);
  if (E.constantes.LSP) {

    // ── LSP: draw completion popup every frame while visible
    // ──────────────────

    // reset flags
    if (lspActiveClient()) {
      lspActiveClient()->completion_just_arrived = 0;
      lspActiveClient()->completion_requested = 0;
    }

    // ── LSP: diagnostic for current line in status bar
    // ────────────────────────
    diag = buffer ? lspUiDiagnosticAtCursor(&E.lsp_diagnostics,
                                                       active->buffer_id,
                                                       buffer->y)
                              : NULL;
    if (diag) {
      i = 0;

      // Copy until newline, \0, or screen width
      while (diag[i] && diag[i] != '\n' && i < E.screencols - 4) {
        single_line[i] = diag[i];
        i++;
      }

      // If message was truncated, add ellipsis
      if (diag[i] != '\0' && diag[i] != '\n') {
        single_line[i++] = '.';
        single_line[i++] = '.';
        single_line[i++] = '.';
      }
      single_line[i] = '\0';
      editorShowStatus("● %s", single_line);
    }
  }
  editorDrawStatusBar(&ab);
  editorDrawMessageBar(&ab);
  if (E.constantes.LSP && lspActiveClient() &&
      lspActiveClient()->state == LSP_READY)
    lspUiDrawInfo(&ab, &E.lsp_info);
  lspUiDrawCompletion(&ab, &E.lsp_completion);
  bufferSwitcherDraw(&ab);
  listPopupDraw(&ab);
  fileFinderDraw(&ab);
  whichKeyDraw(&ab);

  // ── Position cursor (account for gutter width and inlay hints) ──────────────
  cursor_x = active->cursor_x;
  if (buffer && E.constantes.INLAY_HINTS) {
    cursor_x += cursorInlayHintShift(active, buffer);
    if (cursor_x > active->width - editorGutterWidth(buffer) - 1)
      cursor_x = active->width - editorGutterWidth(buffer) - 1;
  }
  snprintf(buf, sizeof(buf), "\x1b[%d;%dH",
           active->cursor_y + active->origin_y + 1,
           cursor_x + active->origin_x + 1 + editorGutterWidth(buffer));
  abAppend(&ab, buf, (int)strlen(buf));
  abAppend(&ab, SHOW_CURSOR, 6);

  if (screenFrameChanged(ab.b, ab.len)) {
    // Outside the frame, which screenDiffWrite() only writes the changed
    // rows of. Repeated with each frame: harmless, and how a new daemon
    // window or a changed MOUSE setting gets it.
    screenWrite(E.constantes.MOUSE ? MOUSE_ON_SEQ : MOUSE_OFF_SEQ, MOUSE_SEQ_LEN);
    screenWrite(E.constantes.EXTENDED_KEYS ? EXTENDED_KEYS_ON_SEQ : EXTENDED_KEYS_OFF_SEQ,
                EXTENDED_KEYS_SEQ_LEN);
    screenWrite(BRACKETED_PASTE_ON_SEQ, BRACKETED_PASTE_SEQ_LEN);
    screenDiffWrite(ab.b, ab.len, E.screenrows + 2, E.screencols);
    screenFrameCache(ab.b, ab.len);
  }
  abFree(&ab);
}
