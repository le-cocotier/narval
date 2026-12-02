/**
 * @file text_rows.c
 * @brief Rows of Utf8Chars as plain memory: the array growing, a row made and freed (see text_rows.h).
 * @details A base-layer file: it uses nothing of the editor. A buffer's lines (buffer.c) and a terminal
 * screen's lines (ansi_parser.c) both go through it.
 */

#include "../include/text_rows.h"
#include "../include/galloc.h"
#include "../include/utf8.h"

#include <string.h>

int textRowsCapacity(int numrows) {
  int cap = 16;
  while (cap < numrows)
    cap *= 2;
  return cap;
}

int textRowInsert(Row **rows, int *numrows, int at, const Utf8Char *string, int len) {
  int needed;
  Row *tmp;
  if (at < 0 || at > *numrows)
    return 0;
  // Grow by doubling instead of one row at a time (which made loading an
  // n-line file O(n) reallocs). No capacity field needed: this is the only
  // place ->row ever grows, it never shrinks, and every other site resets
  // it to NULL — so the array always holds at least textRowsCapacity(numrows).
  needed = *numrows + 1;
  if (!*rows || needed > textRowsCapacity(*numrows)) {
    tmp = (Row *)grealloc(*rows, sizeof(Row) * (size_t)textRowsCapacity(needed));
    if (!tmp)
      return 0;
    *rows = tmp;
  }

  /* Shift existing rows to make room at 'at' — no at++ */
  if (at < *numrows) {
    memmove(&(*rows)[at + 1], &(*rows)[at],
            sizeof(Row) * (*numrows - at)); /* not -at+1 */
  }

  (*rows)[at].size = len;
  (*rows)[at].characters = gcalloc((len + 1), sizeof(Utf8Char));
  (*rows)[at].attrs = NULL;

  if (!(*rows)[at].characters)
    return 0;
  memcpy((*rows)[at].characters, string, len * sizeof(Utf8Char));
  /* always NUL-terminate */
  END_OF_STRING((*rows)[at].characters[len]);

  (*numrows)++;
  return 1;
}

void textRowFree(Row *row) {
  gfree(row->characters);
  gfree(row->attrs);
}
