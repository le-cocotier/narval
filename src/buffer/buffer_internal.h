#ifndef NARVAL_BUFFER_INTERNAL_H_
#define NARVAL_BUFFER_INTERNAL_H_

/**
 * @file buffer_internal.h
 * @brief What the files of the buffer module share among themselves.
 * @details The buffer module is buffer.c (creating, switching, closing and
 * saving buffers; rows and characters), buffer_undo.c (the undo and redo
 * stacks), buffer_edit.c (regions and text edits), buffer_find.c (searching),
 * buffer_git.c (the branch and the per-line diff gutter) and buffer_lsp.c
 * (which language server a buffer belongs to, starting it, keeping it in
 * sync). The rest of the editor uses buffer.h; this header is for those six
 * files, so that a helper they share is declared once.
 */

#include "buffer/buffer_types.h"

// ── buffer.c: row primitives ───────────────────────────────────────────────────
// Pure row mutations: no cursor movement, no undo recording (the callers do
// both, and bufferUndo()/bufferRedo() replay edits through these).
// Splits `row` at character index `col`: the tail becomes a new row after it.
void rowSplitAt(struct buffer_t *buf, int row, int col);
// Merges row + 1 into row (inverse of rowSplitAt() at the same position).
void rowJoinNext(struct buffer_t *buf, int row);
// Inserts one blank row at `at`, and removes the row at `at` (its inverse).
void rowInsertBlank(struct buffer_t *buf, int at);
void rowRemoveAt(struct buffer_t *buf, int at);
// Inserts UTF-8 `text` ('\n' between lines) at (row, col) without recording
// undo, and reports where it ends.
void textInsertRaw(struct buffer_t *buf, int row, int col,
                   const char *text, int *end_row, int *end_col);
// Deletes [start_row:start_col, end_row:end_col) without recording undo and
// returns the deleted text (the caller frees it). The range is clamped to the
// buffer.
char *textDeleteRaw(struct buffer_t *buf, int start_row, int start_col,
                    int end_row, int end_col);

// ── buffer_undo.c: recording ───────────────────────────────────────────────────
// Frees what an UndoList's entries own (the TEXT kinds' strings) and empties it.
void undoListClear(UndoList *list);
// Records one atomic edit for undo. Called from the row-mutation call sites
// (bufferInsertChar, bufferDelChar, ...), never from the primitives above.
void undoRecord(struct buffer_t *buf, const UndoKind kind, const int row,
                const int col, const Utf8Char ch);
// Records a bulk edit (UNDO_INSERT_TEXT or UNDO_DELETE_TEXT) as one entry,
// taking ownership of `text`. `join_previous` adds it to the group of the
// entry recorded just before (a replace is a delete plus an insert).
void undoRecordText(struct buffer_t *buf, const UndoKind kind,
                    const int row, const int col, char *text,
                    const int join_previous);

#endif // NARVAL_BUFFER_INTERNAL_H_
