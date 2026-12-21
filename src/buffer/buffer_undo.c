/**
 * @file buffer_undo.c
 * @brief The undo and redo stacks
 * @details Recording each edit as an entry that undoes itself, grouping the runs that belong together (typing a
 * word, a paste, a multi-edit command) and replaying them in either direction.
 */

#include "buffer/buffer.h"
#include "buffer/buffer_internal.h"
#include "buffer/snippet.h"
#include "core/editor_op.h"
#include "base/galloc.h"
#include "base/project_files.h"

#include <string.h>

/***********************************************************************************************************************
 *
 *                                                 undo / redo
 *
 **********************************************************************************************************************/

#define UNDO_MAX_ENTRIES                                                       \
  4000 // per buffer, per stack — oldest entries evicted past this

/**
 * @brief Frees what an UndoList's entries own (the TEXT kinds' strings)
 * and empties it.
 */
void undoListClear(UndoList *list) {
  int i;
  for (i = 0; i < list->count; i++)
    gfree(list->entries[i].text);
  list->count = 0;
}

void bufferClearUndo(struct buffer_t *buf) {
  undoListClear(&buf->undo_stack);
  undoListClear(&buf->redo_stack);
}

/**
 * @brief Appends one entry to an UndoList, growing it geometrically and
 * evicting the oldest entry once UNDO_MAX_ENTRIES is reached so a very long
 * editing session can't grow this without bound.
 */
static void undoListPush(UndoList *list, const UndoEntry entry) {
  int new_cap;
  UndoEntry *grown;
  if (list->count >= UNDO_MAX_ENTRIES) {
    gfree(list->entries[0].text);
    memmove(list->entries, list->entries + 1,
            sizeof(UndoEntry) * (list->count - 1));
    list->count--;
  }
  if (list->count >= list->capacity) {
    new_cap = list->capacity ? list->capacity * 2 : 64;
    grown = grealloc(list->entries, sizeof(UndoEntry) * new_cap);
    if (!grown) {
      gfree(entry.text);
      return; // best-effort: drop the entry rather than crash
    }
    list->entries = grown;
    list->capacity = new_cap;
  }
  list->entries[list->count++] = entry;
}

/**
 * @brief Records one atomic edit for undo, called from the row-mutation
 * call sites (bufferInsertChar, bufferDelChar, bufferInsertNewLine, ...) —
 * never from bufferRowInsertChar/bufferRowDelChar/rowSplitAt/rowJoinNext
 * themselves, since bufferUndo()/bufferRedo() replay edits by calling those
 * same low-level primitives directly and must not re-record what they're
 * already moving between the undo and redo stacks.
 * @details Any new edit invalidates the redo stack (standard undo/redo
 * behavior — redoing after a fresh edit would replay a now-nonsensical
 * future). Consecutive entries of the same kind at contiguous positions
 * (typing or backspacing a run of characters, or forward-deleting a run at
 * a fixed column) are folded into one group so a single undo/redo call
 * reverses/replays the whole run at once; anything else — a different kind,
 * a cursor jump, or a fresh call right after an undo/redo — starts a new
 * group.
 */
void undoRecord(struct buffer_t *buf, const UndoKind kind, const int row,
                       const int col, const Utf8Char ch) {
  int contiguous;
  UndoEntry entry;
  undoListClear(&buf->redo_stack);

  contiguous = buf->undo_group_hold;
  if (!contiguous && buf->undo_group_open && buf->undo_last_kind == kind &&
      buf->undo_last_row == row &&
      // typing forward, or backspacing (col-1)/forward-deleting (col) at a
      // fixed column
      ((kind == UNDO_INSERT_CHAR && col == buf->undo_last_col + 1) ||
       (kind == UNDO_DELETE_CHAR &&
        (col == buf->undo_last_col - 1 || col == buf->undo_last_col))))
    contiguous = 1;
  if (!contiguous)
    buf->undo_next_group_id++;

  entry = (UndoEntry){.kind = kind,
                      .row = row,
                      .col = col,
                      .ch = ch,
                      .group_id = buf->undo_next_group_id};
  undoListPush(&buf->undo_stack, entry);

  buf->undo_group_open = 1;
  buf->undo_last_kind = kind;
  buf->undo_last_row = row;
  buf->undo_last_col = col;
  snippetNoteEdit(buf, kind, row, col, NULL); // the tab stops of a live snippet follow the text
}

void bufferUndoGroupBegin(struct buffer_t *buf) {
  buf->undo_next_group_id++;
  buf->undo_group_hold = 1;
}

void bufferUndoGroupEnd(struct buffer_t *buf) {
  buf->undo_group_hold = 0;
  // The next edit starts a group of its own.
  buf->undo_group_open = 0;
}

/**
 * @brief Records a bulk edit (UNDO_INSERT_TEXT or UNDO_DELETE_TEXT) as one
 * entry, taking ownership of `text`.
 * @param join_previous Add it to the group of the entry recorded just
 * before (a replace is a delete plus an insert, undone together).
 */
void undoRecordText(struct buffer_t *buf, const UndoKind kind,
                           const int row, const int col, char *text,
                           const int join_previous) {
  UndoEntry entry;
  undoListClear(&buf->redo_stack);
  // Inside bufferUndoGroupBegin()/End() everything shares one group.
  if (!buf->undo_group_hold && (!join_previous || buf->undo_stack.count == 0))
    buf->undo_next_group_id++;
  entry = (UndoEntry){.kind = kind,
                      .row = row,
                      .col = col,
                      .text = text,
                      .group_id = buf->undo_next_group_id};
  undoListPush(&buf->undo_stack, entry);
  // Typing right after a paste starts its own group.
  buf->undo_group_open = 0;
  buf->undo_last_kind = kind;
  snippetNoteEdit(buf, kind, row, col, text); // `text` now belongs to the stack, which still holds it
}

/**
 * @brief Where inserting `text` at (row, col) ends.
 */
static void textEndPosition(const char *text, int row, int col, int *end_row,
                            int *end_col) {
  const unsigned char *p;
  for (p = (const unsigned char *)text; *p; p++) {
    if (*p == '\n') {
      row++;
      col = 0;
    } else if ((*p & 0xC0) != 0x80) {
      col++;
    }
  }
  *end_row = row;
  *end_col = col;
}

/**
 * @brief Undoes the most recent group of edits on `buf` (one atomic edit,
 * or a coalesced run of contiguous ones — see undoRecord()), moving each
 * entry onto the redo stack unchanged so bufferRedo() can replay it
 * forward again. Leaves the cursor at the last-undone edit's position.
 */
void bufferUndo(struct buffer_t *buf) {
  int gid;
  UndoEntry e;
  int end_row;
  int end_col;
  if (buf->undo_stack.count == 0) {
    editorSetStatusMessage("No further undo information");
    return;
  }
  // The tab stops can't follow an undo, and typing next would make the stale
  // ones look current (snippetNoteEdit() re-syncs them with the undo stack).
  if (snippetActive(buf))
    snippetEnd();

  gid = buf->undo_stack.entries[buf->undo_stack.count - 1].group_id;
  while (buf->undo_stack.count > 0 &&
         buf->undo_stack.entries[buf->undo_stack.count - 1].group_id == gid) {
    e = buf->undo_stack.entries[--buf->undo_stack.count];
    switch (e.kind) {
    case UNDO_INSERT_CHAR:
      bufferRowDelChar(buf, &buf->row[e.row], e.col);
      break;
    case UNDO_DELETE_CHAR:
      bufferRowInsertChar(buf, &buf->row[e.row], e.col, &e.ch);
      break;
    case UNDO_SPLIT_LINE:
      rowJoinNext(buf, e.row);
      break;
    case UNDO_JOIN_LINE:
      rowSplitAt(buf, e.row, e.col);
      break;
    case UNDO_INSERT_ROW:
      rowRemoveAt(buf, e.row);
      break;
    case UNDO_INSERT_TEXT:
      textEndPosition(e.text, e.row, e.col, &end_row, &end_col);
      gfree(textDeleteRaw(buf, e.row, e.col, end_row, end_col));
      break;
    case UNDO_DELETE_TEXT:
      textInsertRaw(buf, e.row, e.col, e.text, &end_row, &end_col);
      break;
    }
    undoListPush(&buf->redo_stack, e);
    buf->x = e.col;
    buf->y = e.row;
  }
  buf->undo_group_open =
      0; // the next fresh edit must not merge into what's left
  if (buf->type != TERMINAL_BUFF) {
    buf->dirty++;
    buf->edit_seq++;
  }
  editorSetStatusMessage("Undo");
}

/**
 * @brief Redoes the most recently undone group of edits on `buf`, moving
 * each entry back onto the undo stack unchanged. Leaves the cursor at the
 * last-redone edit's position.
 */
void bufferRedo(struct buffer_t *buf) {
  int gid;
  UndoEntry e;
  int end_row;
  int end_col;
  if (buf->redo_stack.count == 0) {
    editorSetStatusMessage("No further redo information");
    return;
  }
  if (snippetActive(buf))
    snippetEnd(); // as in bufferUndo()

  gid = buf->redo_stack.entries[buf->redo_stack.count - 1].group_id;
  while (buf->redo_stack.count > 0 &&
         buf->redo_stack.entries[buf->redo_stack.count - 1].group_id == gid) {
    e = buf->redo_stack.entries[--buf->redo_stack.count];
    switch (e.kind) {
    case UNDO_INSERT_CHAR:
      bufferRowInsertChar(buf, &buf->row[e.row], e.col, &e.ch);
      break;
    case UNDO_DELETE_CHAR:
      bufferRowDelChar(buf, &buf->row[e.row], e.col);
      break;
    case UNDO_SPLIT_LINE:
      rowSplitAt(buf, e.row, e.col);
      break;
    case UNDO_JOIN_LINE:
      rowJoinNext(buf, e.row);
      break;
    case UNDO_INSERT_ROW:
      rowInsertBlank(buf, e.row);
      break;
    case UNDO_INSERT_TEXT:
      textInsertRaw(buf, e.row, e.col, e.text, &end_row, &end_col);
      break;
    case UNDO_DELETE_TEXT:
      textEndPosition(e.text, e.row, e.col, &end_row, &end_col);
      gfree(textDeleteRaw(buf, e.row, e.col, end_row, end_col));
      break;
    }
    undoListPush(&buf->undo_stack, e);
    buf->x = e.col;
    buf->y = e.row;
    if (e.kind == UNDO_INSERT_TEXT) {
      buf->x = end_col;
      buf->y = end_row;
    }
  }
  buf->undo_group_open = 0;
  if (buf->type != TERMINAL_BUFF) {
    buf->dirty++;
    buf->edit_seq++;
  }
  editorSetStatusMessage("Redo");
}
