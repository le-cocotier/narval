#ifndef TEXT_ROWS_H_
#define TEXT_ROWS_H_

/**
 * Rows of Utf8Chars as plain memory: growing an array of rows, making a row,
 * freeing one. What a buffer's lines and a terminal screen's lines have in
 * common, without any of the editor's bookkeeping (undo, breakpoints,
 * panes, syntax) that a buffer adds when a row goes in (see bufferInsertRow()).
 */

#include "base/text_types.h"

// How many rows the array holds room for when it has `numrows`: a power of
// two, at least 16. An array only grows through these functions, never
// shrinks, so it always has room for textRowsCapacity(numrows) rows.
int textRowsCapacity(int numrows);

// Inserts a copy of the `len` characters of `string` as row `at` (0 to
// *numrows) of the array `*rows` of `*numrows` rows, growing it as needed
// (and moving it: *rows changes). Returns 1 if the row went in, 0 if `at` is
// out of range or memory ran out (nothing changed, bar a shift of the rows
// after `at` when the row itself could not be made).
int textRowInsert(Row **rows, int *numrows, int at, const Utf8Char *string, int len);

// Frees what a row owns (not the Row itself).
void textRowFree(Row *row);

#endif // TEXT_ROWS_H_
