/**
 * @file fold.c
 * @brief Code folding: finding the indented blocks and keeping the collapsed ones (see fold.h).
 */

#include "buffer/fold.h"
#include "base/galloc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ─── Indentation ──────────────────────────────────────────────────────────

/**
 * @brief The indentation of `row` in columns, or -1 for a row that takes no part in the shape of the code:
 * a blank one, and a `#` line at column 0 (a preprocessor directive, or a comment that was left at the margin).
 * @details Without the second rule an `#ifdef` in the middle of a C function would end the function's block,
 * and so would a margin comment in Python.
 */
static int rowIndent(const struct buffer_t *buf, const int row, const int tab_width) {
  const Row *r = &buf->row[row];
  int i;
  int col = 0;
  for (i = 0; i < r->size; i++) {
    if (r->characters[i].length == 1 && r->characters[i].character[0] == ' ')
      col++;
    else if (r->characters[i].length == 1 && r->characters[i].character[0] == '\t')
      col += tab_width;
    else if (r->characters[i].length == 1 && r->characters[i].character[0] == '\r')
      continue;
    else
      break;
  }
  if (i >= r->size)
    return -1;
  if (col == 0 && r->characters[i].length == 1 && r->characters[i].character[0] == '#')
    return -1;
  return col;
}

// The first character of `row` after its indentation (0 when it is not a one-byte one, or the row is blank).
static unsigned char firstChar(const struct buffer_t *buf, const int row) {
  const Row *r = &buf->row[row];
  int i;
  for (i = 0; i < r->size; i++) {
    if (r->characters[i].length != 1)
      return 0;
    if (!strchr(" \t\r", r->characters[i].character[0]))
      return r->characters[i].character[0];
  }
  return 0;
}

// The nearest row before `row` that has an indentation; -1 if none does.
static int prevCounted(const struct buffer_t *buf, const int row, const int tab_width) {
  int r = row - 1;
  while (r >= 0 && rowIndent(buf, r, tab_width) < 0)
    r--;
  return r;
}

/**
 * @brief Whether the `{` starting row `brace` opens the block of the row before it, `h`:
 *     void f()
 *     {
 * @details Not when `h` ends a statement or a block of its own: then the braces stand alone.
 */
static int opensBlockOf(const struct buffer_t *buf, const int brace, const int h, const int tab_width) {
  const Row *r;
  int i;
  if (h < 0 || firstChar(buf, brace) != '{' || firstChar(buf, h) == '{' ||
      rowIndent(buf, h, tab_width) != rowIndent(buf, brace, tab_width))
    return 0;
  r = &buf->row[h];
  for (i = r->size - 1; i > 0; i--)
    if (r->characters[i].length != 1 || !strchr(" \t\r", r->characters[i].character[0]))
      break;
  return r->characters[i].length != 1 || !strchr(";{}", r->characters[i].character[0]);
}

/**
 * @brief The block headed by `h`: its last row, or -1 when the next row that counts is not indented deeper
 * (nor the `{` of a block that is).
 * @details Trailing blank rows are not part of it, so a folded function leaves the gap after it alone.
 */
static int blockEnd(const struct buffer_t *buf, const int h, const int tab_width) {
  const int indent = rowIndent(buf, h, tab_width);
  int r;
  int last = -1;
  int first = 1;
  int ri;
  if (indent < 0)
    return -1;
  for (r = h + 1; r < buf->numrows; r++) {
    ri = rowIndent(buf, r, tab_width);
    if (ri < 0)
      continue;
    if (first && ri == indent && opensBlockOf(buf, r, h, tab_width)) {
      first = 0;
      continue; // the brace is hidden along with the block, if there is one
    }
    first = 0;
    if (ri <= indent)
      break;
    last = r;
  }
  return last;
}

int foldRangeAt(const struct buffer_t *buf, const int row, const int tab_width, int *start, int *end) {
  int r = row;
  int indent;
  int p;
  int pi;
  int e;
  if (!buf || row < 0 || row >= buf->numrows)
    return 0;
  // A blank row belongs to the code above it.
  while (r > 0 && rowIndent(buf, r, tab_width) < 0)
    r--;
  indent = rowIndent(buf, r, tab_width);
  if (indent < 0)
    return 0;
  if (r == row && firstChar(buf, r) && strchr("})]", firstChar(buf, r)) && blockEnd(buf, r, tab_width) < 0) {
    // On the closing line: the block it closes, whose header is the row above it with the same indentation.
    for (p = prevCounted(buf, r, tab_width); p >= 0; p = prevCounted(buf, p, tab_width))
      if (rowIndent(buf, p, tab_width) <= indent)
        break;
    if (p >= 0 && rowIndent(buf, p, tab_width) == indent)
      r = p;
  }
  p = prevCounted(buf, r, tab_width);
  if (opensBlockOf(buf, r, p, tab_width))
    r = p;
  e = blockEnd(buf, r, tab_width);
  if (e >= 0 && (e >= row || firstChar(buf, row) != 0)) {
    *start = r;
    *end = e;
    return 1;
  }
  // Not a header: the innermost block around it.
  for (p = r - 1; p >= 0 && indent > 0; p--) {
    pi = rowIndent(buf, p, tab_width);
    if (pi < 0 || pi >= indent)
      continue;
    indent = pi;
    e = blockEnd(buf, p, tab_width);
    if (e >= row) {
      if (opensBlockOf(buf, p, prevCounted(buf, p, tab_width), tab_width))
        p = prevCounted(buf, p, tab_width);
      *start = p;
      *end = e;
      return 1;
    }
  }
  return 0;
}

// ─── What is collapsed ────────────────────────────────────────────────────

// The last row of the farthest-reaching fold that hides `row`; -1 if none does.
static int coverEnd(const struct buffer_t *buf, const int row) {
  int best = -1;
  int i;
  for (i = 0; i < buf->fold_count && buf->folds[i].start < row; i++)
    if (buf->folds[i].end >= row && buf->folds[i].end > best)
      best = buf->folds[i].end;
  return best;
}

// The header of the outermost fold that hides `row`; -1 if none does.
static int coverStart(const struct buffer_t *buf, const int row) {
  int i;
  for (i = 0; i < buf->fold_count && buf->folds[i].start < row; i++)
    if (buf->folds[i].end >= row)
      return buf->folds[i].start;
  return -1;
}

int foldIsHidden(const struct buffer_t *buf, const int row) {
  return buf->fold_count > 0 && coverEnd(buf, row) >= 0;
}

int foldCollapsedEnd(const struct buffer_t *buf, const int row) {
  int best = -1;
  int i;
  for (i = 0; i < buf->fold_count && buf->folds[i].start <= row; i++)
    if (buf->folds[i].start == row && buf->folds[i].end > best)
      best = buf->folds[i].end;
  return best;
}

int foldHiddenCount(const struct buffer_t *buf, const int row) {
  const int end = foldCollapsedEnd(buf, row);
  return end < 0 ? 0 : end - row;
}

int foldNextVisible(const struct buffer_t *buf, const int row) {
  int n = row + 1;
  int e;
  if (buf->fold_count == 0)
    return n < buf->numrows ? n : buf->numrows;
  while (n < buf->numrows && (e = coverEnd(buf, n)) >= 0)
    n = e + 1;
  return n < buf->numrows ? n : buf->numrows;
}

int foldVisibleHeader(const struct buffer_t *buf, const int row) {
  int r = row;
  int s;
  if (buf->fold_count == 0)
    return row;
  while ((s = coverStart(buf, r)) >= 0)
    r = s;
  return r;
}

int foldPrevVisible(const struct buffer_t *buf, const int row) {
  if (row <= 0)
    return -1;
  return foldVisibleHeader(buf, row - 1);
}

int foldVisibleBetween(const struct buffer_t *buf, const int from, const int to) {
  int hidden = 0;
  int reach = -1; // the last row any fold seen so far hides
  int lo;
  int hi;
  int i;
  if (to <= from)
    return 0;
  for (i = 0; i < buf->fold_count && buf->folds[i].start < to; i++) {
    lo = buf->folds[i].start + 1;
    hi = buf->folds[i].end;
    if (hi <= reach)
      continue;
    if (lo <= reach)
      lo = reach + 1;
    reach = hi;
    if (lo < from)
      lo = from;
    if (hi > to - 1)
      hi = to - 1;
    if (lo <= hi)
      hidden += hi - lo + 1;
  }
  return to - from - hidden;
}

int foldVisibleOffset(const struct buffer_t *buf, const int row, const int n) {
  int r = row;
  int i;
  int next;
  if (buf->fold_count == 0) {
    r = row + n;
    if (r >= buf->numrows)
      r = buf->numrows - 1;
    return r < 0 ? 0 : r;
  }
  for (i = 0; i < n; i++) {
    next = foldNextVisible(buf, r);
    if (next >= buf->numrows)
      break;
    r = next;
  }
  for (i = 0; i > n; i--) {
    next = foldPrevVisible(buf, r);
    if (next < 0)
      break;
    r = next;
  }
  return r;
}

int foldMarkerText(const int hidden, char *out, const size_t size) {
  return snprintf(out, size, "  \xe2\x8b\xaf %d line%s", hidden, hidden == 1 ? "" : "s");
}

int foldViewBottom(const struct buffer_t *buf, const int top, const int height) {
  if (buf->fold_count == 0 || top >= buf->numrows || height <= 0)
    return top + height;
  return foldVisibleOffset(buf, foldVisibleHeader(buf, top), height - 1) + 1;
}

// ─── Changing it ──────────────────────────────────────────────────────────

int foldCollapse(struct buffer_t *buf, const int start, const int end) {
  FoldRange *grown;
  int i;
  if (start < 0 || end <= start || end >= buf->numrows)
    return 0;
  // Sorted by start; searched from the end, where foldCollapseAll() adds.
  for (i = buf->fold_count; i > 0 && buf->folds[i - 1].start >= start; i--)
    if (buf->folds[i - 1].start == start) {
      if (buf->folds[i - 1].end == end)
        return 0;
      buf->folds[i - 1].end = end;
      return 1;
    }
  if (buf->fold_count == buf->fold_cap) {
    grown = grealloc(buf->folds, sizeof(FoldRange) * (size_t)(buf->fold_cap ? buf->fold_cap * 2 : 16));
    if (!grown)
      return 0;
    buf->folds = grown;
    buf->fold_cap = buf->fold_cap ? buf->fold_cap * 2 : 16;
  }
  memmove(&buf->folds[i + 1], &buf->folds[i], sizeof(FoldRange) * (size_t)(buf->fold_count - i));
  buf->folds[i].start = start;
  buf->folds[i].end = end;
  buf->fold_count++;
  return 1;
}

static void removeAt(struct buffer_t *buf, const int i) {
  memmove(&buf->folds[i], &buf->folds[i + 1], sizeof(FoldRange) * (size_t)(buf->fold_count - i - 1));
  buf->fold_count--;
}

int foldExpand(struct buffer_t *buf, const int row) {
  int i;
  int opened = 0;
  for (i = 0; i < buf->fold_count;) {
    if (buf->folds[i].start == row) {
      removeAt(buf, i);
      opened = 1;
    } else
      i++;
  }
  return opened;
}

int foldReveal(struct buffer_t *buf, const int row) {
  int i;
  int opened = 0;
  for (i = 0; i < buf->fold_count;) {
    if (buf->folds[i].start < row && buf->folds[i].end >= row) {
      removeAt(buf, i);
      opened++;
    } else
      i++;
  }
  return opened;
}

int foldCollapseAll(struct buffer_t *buf, const int tab_width) {
  int r;
  int e;
  for (r = 0; r < buf->numrows; r++) {
    if (opensBlockOf(buf, r, prevCounted(buf, r, tab_width), tab_width))
      continue; // part of the row above's block
    e = blockEnd(buf, r, tab_width);
    if (e > r)
      foldCollapse(buf, r, e);
  }
  return buf->fold_count;
}

void foldExpandAll(struct buffer_t *buf) {
  buf->fold_count = 0;
}

int foldToggle(struct buffer_t *buf, const int row, const int tab_width) {
  int start;
  int end;
  if (foldCollapsedEnd(buf, row) >= 0) {
    foldExpand(buf, row);
    return 0;
  }
  if (!foldRangeAt(buf, row, tab_width, &start, &end))
    return -1;
  foldCollapse(buf, start, end);
  return 1;
}

void foldLinesShifted(struct buffer_t *buf, const int at, const int delta) {
  int i;
  int k;
  int b;
  FoldRange *f;
  if (buf->fold_count == 0 || delta == 0)
    return;
  if (delta > 0) {
    for (i = 0; i < buf->fold_count; i++) {
      f = &buf->folds[i];
      if (at <= f->start) {
        f->start += delta;
        f->end += delta;
      } else if (at <= f->end)
        f->end += delta; // rows added inside the block: they are hidden with it
    }
    return;
  }
  k = -delta;
  b = at + k; // the rows [at, b) are gone
  for (i = 0; i < buf->fold_count;) {
    f = &buf->folds[i];
    if (f->start >= at && f->start < b) { // the header went
      removeAt(buf, i);
      continue;
    }
    if (f->start >= b)
      f->start -= k;
    if (f->end >= b)
      f->end -= k;
    else if (f->end >= at)
      f->end = at - 1;
    if (f->end <= f->start) {
      removeAt(buf, i);
      continue;
    }
    i++;
  }
}

void foldValidate(struct buffer_t *buf) {
  int i;
  for (i = 0; i < buf->fold_count;) {
    if (buf->folds[i].start < 0 || buf->folds[i].end >= buf->numrows ||
        buf->folds[i].end <= buf->folds[i].start)
      removeAt(buf, i);
    else
      i++;
  }
}

void foldFree(struct buffer_t *buf) {
  gfree(buf->folds);
  buf->folds = NULL;
  buf->fold_count = 0;
  buf->fold_cap = 0;
}
