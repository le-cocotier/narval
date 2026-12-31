/**
 * @file buffer_find.c
 * @brief Searching a buffer
 * @details Forward and backward search from the cursor, and the whole word under it.
 */

#include "buffer/buffer.h"
#include "buffer/buffer_internal.h"
#include "core/editor_op.h"
#include "base/galloc.h"
#include "core/input.h"
#include "base/project_files.h"

#include <string.h>

/**
 * @brief Maps a byte offset into a row's utf8ToString() rendering back to
 * a character index into row->characters[] — needed because strstr()
 * matches are byte offsets, but buf->x is a character index, and the two
 * only coincide for pure-ASCII content.
 */
static int bufferByteOffsetToCharIndex(Row *row, int byte_offset) {
  int bytes = 0;
  int i;
  for (i = 0; i < row->size; i++) {
    if (bytes == byte_offset)
      return i;
    bytes += row->characters[i].length;
  }
  return row->size;
}

/**
 * @brief Finds the last occurrence of needle in haystack starting before
 * byte offset max_byte (exclusive) — strstr() only ever finds the first,
 * which is the wrong direction for a reverse search.
 */
static char *bufferFindLastMatchBefore(const char *haystack, const char *needle,
                                       int max_byte) {
  char *result = NULL;
  const char *search_from = haystack;
  char *match;
  while (1) {
    match = strstr(search_from, needle);
    if (!match || (int)(match - haystack) >= max_byte)
      break;
    result = match;
    search_from = match + 1;
  }
  return result;
}

/**
 * @brief Searches for a string in the document
 * @details Prompts user for a search query, then searches forward from current
 * cursor position (starting just after the cursor on the current line, so
 * repeated searches step to the next match instead of re-matching in
 * place). Updates cursor position to the first match found. Does not wrap
 * around past the end of the buffer.
 * @note Updates global editor state E (cursor position, row_offset)
 * @note Search is case-sensitive
 * @see editorPrompt()
 */
void bufferFind(struct buffer_t *buf) {
  Utf8Char *query;
  char *query_str;
  int i;
  Row *row;
  char *row_str;
  int start_char;
  int start_byte;
  int c;
  int row_bytes;
  char *match;
  appDebug("searching\n");
  query = editorPrompt("Search: %u (ESC to cancel)", NULL, 0);
  if (!query)
    return;

  query_str = (char *)utf8ToString(query);
  gfree(query);
  if (query_str[0] == '\0') {
    gfree(query_str);
    return;
  }

  for (i = buf->y; i < buf->numrows; i++) {
    row = &buf->row[i];
    row_str = (char *)utf8ToString(row->characters);

    start_char = (i == buf->y) ? buf->x + 1 : 0;
    start_byte = 0;
    for (c = 0; c < start_char && c < row->size; c++)
      start_byte += row->characters[c].length;
    row_bytes = (int)strlen(row_str);
    if (start_byte > row_bytes)
      start_byte = row_bytes;

    match = strstr(row_str + start_byte, query_str);
    if (match) {
      buf->y = i;
      buf->x = bufferByteOffsetToCharIndex(row, (int)(match - row_str));
      gfree(row_str);
      break;
    }
    gfree(row_str);
  }
  gfree(query_str);
}

/**
 * @brief Searches backward for a string in the document
 * @details Mirrors bufferFind() but scans from the current cursor position
 * back toward the start of the buffer, stopping at the last match before
 * the cursor on the current line. Does not wrap around past the start.
 * @see bufferFind()
 */
void bufferFindReverse(struct buffer_t *buf) {
  Utf8Char *query;
  char *query_str;
  int i;
  Row *row;
  char *row_str;
  int end_char;
  int end_byte;
  int c;
  char *match;
  appDebug("searching\n");
  query = editorPrompt("Reverse search: %u (ESC to cancel)", NULL, 0);
  if (!query)
    return;

  query_str = (char *)utf8ToString(query);
  gfree(query);
  if (query_str[0] == '\0') {
    gfree(query_str);
    return;
  }

  // An empty buffer has no row at all, not even under the cursor.
  for (i = buf->y < buf->numrows ? buf->y : buf->numrows - 1; i >= 0; i--) {
    row = &buf->row[i];
    row_str = (char *)utf8ToString(row->characters);

    end_char = (i == buf->y) ? buf->x : row->size;
    end_byte = 0;
    for (c = 0; c < end_char && c < row->size; c++)
      end_byte += row->characters[c].length;

    match = bufferFindLastMatchBefore(row_str, query_str, end_byte);
    if (match) {
      buf->y = i;
      buf->x = bufferByteOffsetToCharIndex(row, (int)(match - row_str));
      gfree(row_str);
      break;
    }
    gfree(row_str);
  }
  gfree(query_str);
}

/**
 * @brief Whether a cell belongs to a word for buffer-find-word: ASCII
 * letters, digits and '_' (so identifiers like my_var match whole), plus
 * any multi-byte UTF-8 character, so accented words aren't cut in two.
 */
static int bufferIsWordChar(const Utf8Char *ch) {
  unsigned char c;
  if (ch->length > 1)
    return 1;
  c = ch->character[0];
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

static int bufferCharEqual(const Utf8Char *a, const Utf8Char *b) {
  return a->length == b->length &&
         memcmp(a->character, b->character, (size_t)a->length) == 0;
}

/**
 * @brief Whether the n characters of word sit at column col of row as a
 * whole word (not preceded or followed by another word character).
 */
static int bufferWordMatchAt(const Row *row, int col, const Utf8Char *word,
                             int n) {
  int i;
  if (col < 0 || col + n > row->size)
    return 0;
  if (col > 0 && bufferIsWordChar(&row->characters[col - 1]))
    return 0;
  if (col + n < row->size && bufferIsWordChar(&row->characters[col + n]))
    return 0;
  for (i = 0; i < n; i++)
    if (!bufferCharEqual(&row->characters[col + i], &word[i]))
      return 0;
  return 1;
}

/**
 * @brief Moves the cursor to the next (or previous) whole-word occurrence
 * of the word under the cursor, like Vim's * and #
 * @details When the cursor isn't on a word, the first word after it on the
 * same line is used. The search is case-sensitive, wraps around the ends of
 * the buffer, and lands on the start of the match. The status bar says when
 * the search wrapped or when the word has no other occurrence.
 * @param buf Buffer to search in
 * @param reverse 0 to search forward, 1 to search backward
 */
void bufferFindWordAtCursor(struct buffer_t *buf, int reverse) {
  Row *row;
  int start;
  int end;
  int n;
  int k;
  int r;
  int c;
  int from;
  int to;
  char *word_str;

  if (!buf || buf->numrows == 0 || buf->y >= buf->numrows)
    return;
  row = &buf->row[buf->y];

  start = buf->x;
  while (start < row->size && !bufferIsWordChar(&row->characters[start]))
    start++;
  if (start >= row->size) {
    editorSetStatusMessage("No word under cursor");
    return;
  }
  while (start > 0 && bufferIsWordChar(&row->characters[start - 1]))
    start--;
  end = start;
  while (end < row->size && bufferIsWordChar(&row->characters[end]))
    end++;
  n = end - start;

  /* k = 0 is the rest of the cursor's row past the word's start, k = 1 ..
   * numrows - 1 the other rows in search order, and k = numrows the
   * cursor's row again from the other side, which ends on the word itself. */
  for (k = 0; k <= buf->numrows; k++) {
    if (reverse)
      r = ((buf->y - k) % buf->numrows + buf->numrows) % buf->numrows;
    else
      r = (buf->y + k) % buf->numrows;
    row = &buf->row[r];

    if (reverse) {
      from = (k == 0) ? start - 1 : row->size - n;
      to = (k == buf->numrows) ? start : 0;
      for (c = from; c >= to; c--)
        if (bufferWordMatchAt(row, c, buf->row[buf->y].characters + start, n))
          goto found;
    } else {
      from = (k == 0) ? start + 1 : 0;
      to = (k == buf->numrows) ? start : row->size - n;
      for (c = from; c <= to; c++)
        if (bufferWordMatchAt(row, c, buf->row[buf->y].characters + start, n))
          goto found;
    }
  }
  return;

found:
  if (r == buf->y && c == start) {
    word_str = (char *)utf8ToNString(buf->row[buf->y].characters + start, n);
    editorSetStatusMessage("Only occurrence of \"%s\"", word_str);
    gfree(word_str);
  } else if (reverse ? (r > buf->y || (r == buf->y && c > start))
                     : (r < buf->y || (r == buf->y && c < start))) {
    editorSetStatusMessage(reverse ? "Search wrapped to the bottom"
                                   : "Search wrapped to the top");
  }
  buf->y = r;
  buf->x = c;
}
