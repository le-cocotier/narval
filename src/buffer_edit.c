/**
 * @file buffer_edit.c
 * @brief Selection and text edits
 * @details The region between the mark and the cursor (bufferRegionBounds, bufferGetRegionText, bufferDeleteRegion),
 * inserting text in bulk, and applying a list of text edits (a formatter's, a rename's) as one undoable step.
 */

#include "../include/buffer.h"
#include "../include/buffer_internal.h"
#include "../include/galloc.h"
#include "../include/project_files.h"
#include "../include/utils.h"

#include <string.h>

/***********************************************************************************************************************
 *
 *                                                 selection / region
 *
 **********************************************************************************************************************/

/**
 * @brief Normalizes (buf->mark_x, buf->mark_y) and (buf->x, buf->y) into
 * document order, regardless of which one the user set first.
 */
void bufferRegionBounds(struct buffer_t *buf, int *start_row, int *start_col,
                        int *end_row, int *end_col) {
  int before = (buf->mark_y < buf->y) ||
               (buf->mark_y == buf->y && buf->mark_x <= buf->x);
  if (before) {
    *start_row = buf->mark_y;
    *start_col = buf->mark_x;
    *end_row = buf->y;
    *end_col = buf->x;
  } else {
    *start_row = buf->y;
    *start_col = buf->x;
    *end_row = buf->mark_y;
    *end_col = buf->mark_x;
  }
}

/**
 * @brief Extracts the text in [start_row:start_col, end_row:end_col) as a
 * plain '\n'-joined, NUL-terminated C string. Caller must gfree() it.
 */
char *bufferGetRegionText(struct buffer_t *buf, int start_row, int start_col,
                          int end_row, int end_col) {
  size_t cap = 256, len = 0;
  char *text = galloc(cap);
  int row;
  Row *r;
  int from;
  int to;
  int c;
  Utf8Char *ch;
  char *grown;
  if (!text)
    return NULL;

  for (row = start_row; row <= end_row && row < buf->numrows; row++) {
    r = &buf->row[row];
    from = (row == start_row) ? start_col : 0;
    to = (row == end_row) ? end_col : r->size;
    if (to > r->size)
      to = r->size;

    for (c = from; c < to; c++) {
      ch = &r->characters[c];
      if (len + (size_t)ch->length + 2 > cap) {
        cap *= 2;
        grown = grealloc(text, cap);
        if (!grown) {
          gfree(text);
          return NULL;
        }
        text = grown;
      }
      memcpy(text + len, ch->character, ch->length);
      len += ch->length;
    }
    if (row != end_row) {
      if (len + 2 > cap) {
        cap *= 2;
        grown = grealloc(text, cap);
        if (!grown) {
          gfree(text);
          return NULL;
        }
        text = grown;
      }
      text[len++] = '\n';
    }
  }
  text[len] = '\0';
  return text;
}

/**
 * @brief Deletes [start_row:start_col, end_row:end_col) from `buf` as one
 * undo entry (UNDO_DELETE_TEXT). Leaves the cursor at the deletion's start.
 */
static void deleteRegion(struct buffer_t *buf, int start_row, int start_col,
                         int end_row, int end_col, int join_previous) {
  char *deleted;
  if (buf->state == READ_ONLY)
    return;
  // See bufferInsertChar()'s comment — kill-region reaching a terminal
  // buffer's rows this way is the same class of bug.
  if (buf->type == TERMINAL_BUFF)
    return;
  if (start_row > end_row || (start_row == end_row && start_col >= end_col))
    return;
  if (start_row >= buf->numrows)
    return;

  deleted = textDeleteRaw(buf, start_row, start_col, end_row, end_col);
  if (deleted && deleted[0])
    undoRecordText(buf, UNDO_DELETE_TEXT, start_row, start_col, deleted,
                   join_previous);
  else
    gfree(deleted);
  buf->x = start_col;
  buf->y = start_row;
  if (buf->type != TERMINAL_BUFF) {
    buf->dirty++;
    buf->edit_seq++;
  }
}

void bufferDeleteRegion(struct buffer_t *buf, int start_row, int start_col,
                        int end_row, int end_col) {
  deleteRegion(buf, start_row, start_col, end_row, end_col, 0);
}

/**
 * @brief Inserts `text` (may contain '\n') at (row, col) as one undo entry
 * (UNDO_INSERT_TEXT) and leaves the cursor after it.
 */
static void insertText(struct buffer_t *buf, int row, int col, const char *text,
                       int join_previous) {
  int end_row;
  int end_col;
  char *copy;
  if (!text || !text[0])
    return;
  copy = utilStrdup(text);
  if (!copy)
    return;
  textInsertRaw(buf, row, col, text, &end_row, &end_col);
  undoRecordText(buf, UNDO_INSERT_TEXT, row, col, copy, join_previous);
  buf->x = end_col;
  buf->y = end_row;
  if (buf->type != TERMINAL_BUFF) {
    buf->dirty++;
    buf->edit_seq++;
  }
}

void bufferInsertText(struct buffer_t *buf, const char *text) {
  if (!buf || buf->state == READ_ONLY || buf->type == TERMINAL_BUFF)
    return;
  if (buf->numrows > 0 && buf->y < buf->numrows &&
      buf->x > buf->row[buf->y].size)
    buf->x = buf->row[buf->y].size;
  if (buf->y > buf->numrows)
    buf->y = buf->numrows;
  insertText(buf, buf->y, buf->x, text, 0);
}

/***********************************************************************************************************************
 *
 *                                                 generic text-edit application
 *
 **********************************************************************************************************************/

/**
 * @brief Replaces [start_row:start_col, end_row:end_col) in `buf` with
 * new_text (may contain '\n', may be empty for a pure deletion). Unlike
 * bufferInsertChar()/bufferInsertNewLine(), this takes `buf` explicitly and
 * never touches splitScreenGetActivePane() — the target may not even be
 * the currently-displayed buffer (an LSP rename can touch files the user
 * hasn't switched to). Goes through the same undo-recorded primitives as
 * everything else, so LSP edits are undoable too.
 */
void bufferApplyTextEdit(struct buffer_t *buf, int start_row, int start_col,
                         int end_row, int end_col, const char *new_text) {
  int replaced;
  if (buf->state == READ_ONLY)
    return;
  // No LSP server is ever registered for a terminal's own pseudo-
  // extension, so this shouldn't be reachable for one in practice — kept
  // anyway, same reasoning as bufferInsertChar()'s comment, since nothing
  // else stops a future caller from targeting one directly.
  if (buf->type == TERMINAL_BUFF)
    return;

  // Defensive clamp: a server's reported range should always be in
  // bounds, but a stale/misaligned response should never be allowed to
  // read past the row array.
  if (start_row < 0)
    start_row = 0;
  if (start_col < 0)
    start_col = 0;
  if (end_row < 0)
    end_row = 0;
  if (end_col < 0)
    end_col = 0;
  if (start_row >= buf->numrows)
    start_row = buf->numrows > 0 ? buf->numrows - 1 : 0;
  if (end_row >= buf->numrows)
    end_row = buf->numrows > 0 ? buf->numrows - 1 : 0;
  if (buf->numrows > 0) {
    if (start_col > buf->row[start_row].size)
      start_col = buf->row[start_row].size;
    if (end_col > buf->row[end_row].size)
      end_col = buf->row[end_row].size;
  }

  replaced =
      start_row < end_row || (start_row == end_row && start_col < end_col);
  if (replaced)
    deleteRegion(buf, start_row, start_col, end_row, end_col, 0);
  buf->x = start_col;
  buf->y = start_row;
  // The insert joins the delete's group, so the replace undoes in one go.
  insertText(buf, start_row, start_col, new_text, replaced);
}
