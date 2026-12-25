/**
 * @file test_fold.c
 * @brief Unit tests for code folding (fold.c): finding blocks, what a collapsed fold hides, and keeping the
 * folds on their rows as the text is edited.
 */

#include "test.h"
#include "buffer/buffer.h"
#include "buffer/fold.h"
#include "base/galloc.h"

#include <stdio.h>

// Rows: 0 void a() {
//       1     one;
//       2     if (x) {
//       3         two;
//       4     }
//       5 }
//       6
//       7 void b() {
//       8     three;
//       9 }
static Buffer *sample(void) {
  return testBufferFromText("void a() {\n    one;\n    if (x) {\n        two;\n    }\n}\n\nvoid b() {\n    three;\n}");
}

static void testFindsBlocks(void) {
  Buffer *buf = sample();
  int s, e;
  CHECK_INT(foldRangeAt(buf, 0, 4, &s, &e), 1);
  CHECK_INT(s, 0);
  CHECK_INT(e, 4); // the closing } stays out of it
  CHECK_INT(foldRangeAt(buf, 2, 4, &s, &e), 1);
  CHECK_INT(s, 2);
  CHECK_INT(e, 3);
  // From inside a block: the innermost one around the row.
  CHECK_INT(foldRangeAt(buf, 3, 4, &s, &e), 1);
  CHECK_INT(s, 2);
  CHECK_INT(foldRangeAt(buf, 1, 4, &s, &e), 1);
  CHECK_INT(s, 0);
  // On a closing line: the block it closes.
  CHECK_INT(foldRangeAt(buf, 5, 4, &s, &e), 1);
  CHECK_INT(s, 0);
  CHECK_INT(foldRangeAt(buf, 4, 4, &s, &e), 1);
  CHECK_INT(s, 2);
  // The blank row between two functions is in neither.
  CHECK_INT(foldRangeAt(buf, 6, 4, &s, &e), 0);
  CHECK_INT(foldRangeAt(buf, 7, 4, &s, &e), 1);
  CHECK_INT(e, 8);
  bufferFree(buf);
}

static void testBlankAndDirectiveRowsDoNotEndABlock(void) {
  Buffer *buf = testBufferFromText("def f():\n    a = 1\n\n# note\n#ifdef X\n    b = 2\nz = 3");
  int s, e;
  CHECK_INT(foldRangeAt(buf, 0, 4, &s, &e), 1);
  CHECK_INT(e, 5);
  bufferFree(buf);
}

static void testBraceOnItsOwnLine(void) {
  // 0 int f(void)  1 {  2 g();  3 if (x)  4 {  5 h();  6 }  7 }  8 k();  9 {  10 m();  11 }
  Buffer *buf = testBufferFromText("int f(void)\n{\n  g();\n  if (x)\n  {\n    h();\n  }\n}\nk();\n{\n  m();\n}");
  int s, e;
  int row;
  for (row = 0; row <= 2; row++) { // from the name, the brace or inside: the same fold
    CHECK_INT(foldRangeAt(buf, row, 4, &s, &e), 1);
    CHECK_INT(s, 0);
    CHECK_INT(e, 6);
  }
  CHECK_INT(foldRangeAt(buf, 7, 4, &s, &e), 1);
  CHECK_INT(s, 0);
  CHECK_INT(foldRangeAt(buf, 6, 4, &s, &e), 1);
  CHECK_INT(s, 3);
  CHECK_INT(e, 5);
  // Braces after a finished statement stand alone.
  CHECK_INT(foldRangeAt(buf, 8, 4, &s, &e), 0);
  CHECK_INT(foldRangeAt(buf, 9, 4, &s, &e), 1);
  CHECK_INT(s, 9);
  CHECK_INT(foldCollapseAll(buf, 4), 3);
  bufferFree(buf);
}

static void testViewBottom(void) {
  Buffer *buf = sample();
  CHECK_INT(foldViewBottom(buf, 2, 20), 22);
  foldToggle(buf, 0, 4);
  CHECK_INT(foldViewBottom(buf, 0, 3), 7); // shows 0, 5, 6
  CHECK_INT(foldViewBottom(buf, 0, 20), 10);
  bufferFree(buf);
}

// Folding, with typing and undo in between, never leaves a fold off the rows or a view that skips past the end.
static void testRandomEditsKeepFoldsValid(void) {
  Buffer *buf = sample();
  unsigned seed = 7;
  int step;
  int i;
  int a;
  int b;
  int r;
  int seen;
  for (step = 0; step < 4000; step++) {
    seed = seed * 1103515245u + 12345u;
    a = (int)((seed >> 16) % (unsigned)buf->numrows);
    b = a + (int)((seed >> 8) % 3u);
    if (b >= buf->numrows)
      b = buf->numrows - 1;
    switch ((seed >> 24) % 6u) {
    case 0: bufferApplyTextEdit(buf, a, 0, a, 0, "if (y) {\n    z;\n}\n"); break;
    case 1: bufferDeleteRegion(buf, a, 0, b, buf->row[b].size); break;
    case 2: bufferUndo(buf); break;
    case 3: foldToggle(buf, a, 4); break;
    case 4: foldCollapseAll(buf, 4); break;
    default: foldReveal(buf, a); CHECK_INT(foldIsHidden(buf, a), 0); break;
    }
    for (i = 0; i < buf->fold_count; i++) {
      CHECK(buf->folds[i].start >= 0 && buf->folds[i].start < buf->folds[i].end);
      CHECK(buf->folds[i].end < buf->numrows);
      CHECK(i == 0 || buf->folds[i - 1].start <= buf->folds[i].start);
    }
    seen = 0;
    for (r = 0; r < buf->numrows; r = foldNextVisible(buf, r))
      seen++;
    CHECK_INT(foldVisibleBetween(buf, 0, buf->numrows), seen);
  }
  bufferFree(buf);
}

static void testTabsCountAsTabWidth(void) {
  Buffer *buf = testBufferFromText("if x:\n\ty = 1\n\t\tz = 2\nw");
  int s, e;
  CHECK_INT(foldRangeAt(buf, 0, 4, &s, &e), 1);
  CHECK_INT(e, 2);
  CHECK_INT(foldRangeAt(buf, 1, 4, &s, &e), 1);
  CHECK_INT(s, 1);
  CHECK_INT(e, 2);
  bufferFree(buf);
}

static void testNothingToFoldInFlatText(void) {
  Buffer *buf = testBufferFromText("a\nb\nc");
  int s, e;
  CHECK_INT(foldRangeAt(buf, 1, 4, &s, &e), 0);
  CHECK_INT(foldToggle(buf, 1, 4), -1);
  bufferFree(buf);
}

static void testCollapseHidesRows(void) {
  Buffer *buf = sample();
  CHECK_INT(foldToggle(buf, 0, 4), 1);
  CHECK_INT(foldIsHidden(buf, 0), 0);
  CHECK_INT(foldIsHidden(buf, 1), 1);
  CHECK_INT(foldIsHidden(buf, 4), 1);
  CHECK_INT(foldIsHidden(buf, 5), 0);
  CHECK_INT(foldCollapsedEnd(buf, 0), 4);
  CHECK_INT(foldHiddenCount(buf, 0), 4);
  CHECK_INT(foldNextVisible(buf, 0), 5);
  CHECK_INT(foldPrevVisible(buf, 5), 0);
  CHECK_INT(foldVisibleHeader(buf, 3), 0);
  CHECK_INT(foldVisibleBetween(buf, 0, 8), 4); // rows 0, 5, 6, 7
  CHECK_INT(foldVisibleOffset(buf, 0, 2), 6);
  CHECK_INT(foldVisibleOffset(buf, 7, -2), 5);
  CHECK_INT(foldVisibleOffset(buf, 7, -20), 0);
  CHECK_INT(foldVisibleOffset(buf, 7, 20), 9);
  // The same key opens it again.
  CHECK_INT(foldToggle(buf, 0, 4), 0);
  CHECK_INT(foldIsHidden(buf, 1), 0);
  CHECK_INT(foldNextVisible(buf, 0), 1);
  bufferFree(buf);
}

static void testNestedFoldsStayCollapsedInsideAnOpenedOne(void) {
  Buffer *buf = sample();
  CHECK_INT(foldCollapseAll(buf, 4), 3);
  CHECK_INT(foldNextVisible(buf, 0), 5);
  foldExpand(buf, 0);
  // The block inside is still collapsed.
  CHECK_INT(foldNextVisible(buf, 0), 1);
  CHECK_INT(foldNextVisible(buf, 2), 4);
  CHECK_INT(foldIsHidden(buf, 3), 1);
  CHECK_INT(foldVisibleBetween(buf, 0, 6), 5); // rows 0 1 2 4 5
  foldExpandAll(buf);
  CHECK_INT(buf->fold_count, 0);
  CHECK_INT(foldNextVisible(buf, 2), 3);
  bufferFree(buf);
}

static void testRevealOpensTheFoldsAround(void) {
  Buffer *buf = sample();
  foldCollapseAll(buf, 4);
  CHECK_INT(foldReveal(buf, 3), 2); // the one around row 3, and the one around that
  CHECK_INT(foldIsHidden(buf, 3), 0);
  CHECK_INT(foldReveal(buf, 3), 0);
  // The function below is still folded.
  CHECK_INT(foldIsHidden(buf, 8), 1);
  bufferFree(buf);
}

static void testFoldsFollowInsertedRows(void) {
  Utf8Char empty = {{0}, 0};
  Buffer *buf = sample();
  foldToggle(buf, 7, 4); // rows 8..8 of b()
  CHECK_INT(foldCollapsedEnd(buf, 7), 8);
  // A row goes in above it ...
  bufferInsertRow(buf, 0, &empty, 0);
  CHECK_INT(foldCollapsedEnd(buf, 8), 9);
  CHECK_INT(foldCollapsedEnd(buf, 7), -1);
  // ... and one inside it: the block grows.
  bufferInsertRow(buf, 9, &empty, 0);
  CHECK_INT(foldCollapsedEnd(buf, 8), 10);
  // One after it: not part of it.
  bufferInsertRow(buf, 11, &empty, 0);
  CHECK_INT(foldCollapsedEnd(buf, 8), 10);
  bufferFree(buf);
}

static void testFoldsFollowRemovedRows(void) {
  Buffer *buf = sample();
  foldToggle(buf, 7, 4);
  foldToggle(buf, 2, 4);
  CHECK_INT(buf->fold_count, 2);
  // Rows 0..1 removed: both move up by two.
  foldLinesShifted(buf, 0, -2);
  CHECK_INT(foldCollapsedEnd(buf, 0), 1);
  CHECK_INT(foldCollapsedEnd(buf, 5), 6);
  // The header of the first removed: the fold is gone.
  foldLinesShifted(buf, 0, -1);
  CHECK_INT(buf->fold_count, 1);
  // Rows cut out of the middle of the other one: it shrinks.
  foldLinesShifted(buf, 5, -1);
  CHECK_INT(buf->fold_count, 0); // it had a single row, now none
  bufferFree(buf);
}

static void testValidateDropsFoldsPastTheEnd(void) {
  Buffer *buf = sample();
  foldToggle(buf, 7, 4);
  buf->folds[0].end = 40;
  foldValidate(buf);
  CHECK_INT(buf->fold_count, 0);
  bufferFree(buf);
}

static void testMarkerText(void) {
  char text[48];
  int len = foldMarkerText(12, text, sizeof(text));
  CHECK_STR(text, "  \xe2\x8b\xaf 12 lines");
  CHECK_INT(len - 2, 12);
  foldMarkerText(1, text, sizeof(text));
  CHECK_STR(text, "  \xe2\x8b\xaf 1 line");
}

int main(void) {
  testInit();
  testFindsBlocks();
  testBlankAndDirectiveRowsDoNotEndABlock();
  testTabsCountAsTabWidth();
  testBraceOnItsOwnLine();
  testViewBottom();
  testRandomEditsKeepFoldsValid();
  testNothingToFoldInFlatText();
  testCollapseHidesRows();
  testNestedFoldsStayCollapsedInsideAnOpenedOne();
  testRevealOpensTheFoldsAround();
  testFoldsFollowInsertedRows();
  testFoldsFollowRemovedRows();
  testValidateDropsFoldsPastTheEnd();
  testMarkerText();
  return testDone();
}
