/**
 * @file test_jumplist.c
 * @brief Unit tests for the jump list (jumplist.c): recording, back and forward, de-duplication and the cap.
 */

#include "test.h"
#include "project/jumplist.h"

#include <stdio.h>

static JumpList list;

static void reset(void) { jumpListFree(&list); }

// Goes back from (path, line) and checks where it lands.
static void expectBack(const char *from_path, const int from_line, const char *path, const int line, const int col) {
  JumpEntry e;
  CHECK_INT(jumpListBack(&list, from_path, from_line, 0, &e), 1);
  CHECK_STR(e.path, path);
  CHECK_INT(e.line, line);
  CHECK_INT(e.col, col);
}

static void expectForward(const char *path, const int line) {
  JumpEntry e;
  CHECK_INT(jumpListForward(&list, &e), 1);
  CHECK_STR(e.path, path);
  CHECK_INT(e.line, line);
}

static void testEmpty(void) {
  JumpEntry e;
  reset();
  CHECK_INT(jumpListBack(&list, "/a.c", 1, 0, &e), 0);
  CHECK_INT(jumpListForward(&list, &e), 0);
  CHECK_INT(list.count, 0);
}

static void testBackThenForward(void) {
  JumpEntry e;
  reset();
  jumpListPush(&list, "/a.c", 5, 2); // jumped away from a.c:5
  jumpListPush(&list, "/b.c", 20, 0); // ... then from b.c:20
  expectBack("/c.c", 1, "/b.c", 20, 0); // now in c.c:1: back is b.c, and c.c:1 was remembered
  expectBack("/b.c", 20, "/a.c", 5, 2);
  CHECK_INT(jumpListBack(&list, "/a.c", 5, 2, &e), 0); // the start of the list
  expectForward("/b.c", 20);
  expectForward("/c.c", 1);
  CHECK_INT(jumpListForward(&list, &e), 0); // the tip
  reset();
}

static void testPushDedupesTheLine(void) {
  reset();
  jumpListPush(&list, "/a.c", 5, 1);
  jumpListPush(&list, "/b.c", 7, 0);
  jumpListPush(&list, "/a.c", 5, 9); // same file and line: moved to the end, not repeated
  CHECK_INT(list.count, 2);
  CHECK_STR(list.entries[0].path, "/b.c");
  CHECK_STR(list.entries[1].path, "/a.c");
  CHECK_INT(list.entries[1].col, 9);
  jumpListPush(&list, "/a.c", 6, 0); // another line: a new entry
  CHECK_INT(list.count, 3);
  reset();
}

static void testPushDropsWhatIsAhead(void) {
  reset();
  jumpListPush(&list, "/a.c", 1, 0);
  jumpListPush(&list, "/b.c", 2, 0);
  jumpListPush(&list, "/c.c", 3, 0);
  expectBack("/d.c", 4, "/c.c", 3, 0); // list: a b c d, on c
  expectBack("/c.c", 3, "/b.c", 2, 0); // on b
  jumpListPush(&list, "/b.c", 2, 0); // jumping from b again: c and d are gone
  CHECK_INT(list.count, 2);
  CHECK_STR(list.entries[0].path, "/a.c");
  CHECK_STR(list.entries[1].path, "/b.c");
  {
    JumpEntry e;
    CHECK_INT(jumpListForward(&list, &e), 0);
  }
  expectBack("/e.c", 5, "/b.c", 2, 0);
  reset();
}

static void testBackFromTheSameLineAsTheLastEntry(void) {
  JumpEntry e;
  reset();
  jumpListPush(&list, "/a.c", 5, 0);
  // Back to where the last jump started, when already there: nothing before it.
  CHECK_INT(jumpListBack(&list, "/a.c", 5, 3, &e), 0);
  reset();
}

static void testBackFromOutsideAFile(void) {
  JumpEntry e;
  reset();
  jumpListPush(&list, "/a.c", 5, 0);
  jumpListPush(&list, "/b.c", 6, 0);
  // From a list buffer (no path): lands on the last entry, nothing is recorded.
  CHECK_INT(jumpListBack(&list, "", 0, 0, &e), 1);
  CHECK_STR(e.path, "/b.c");
  CHECK_INT(list.count, 2);
  reset();
}

static void testCap(void) {
  char path[32];
  int i;
  reset();
  for (i = 0; i < JUMP_LIST_MAX + 25; i++) {
    snprintf(path, sizeof(path), "/f%d.c", i);
    jumpListPush(&list, path, i, 0);
  }
  CHECK_INT(list.count, JUMP_LIST_MAX);
  CHECK_STR(list.entries[0].path, "/f25.c"); // the oldest went
  CHECK_INT(list.pos, JUMP_LIST_MAX);
  reset();
}

static void testIgnoresEmptyPath(void) {
  reset();
  jumpListPush(&list, "", 1, 1);
  jumpListPush(&list, NULL, 1, 1);
  CHECK_INT(list.count, 0);
  reset();
}

int main(void) {
  testInit();
  testEmpty();
  testBackThenForward();
  testPushDedupesTheLine();
  testPushDropsWhatIsAhead();
  testBackFromTheSameLineAsTheLastEntry();
  testBackFromOutsideAFile();
  testCap();
  testIgnoresEmptyPath();
  return testDone();
}
