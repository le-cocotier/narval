/**
 * @file test_session.c
 * @brief Unit tests for the session file (session.c): what is written reads
 * back the same, and a damaged file is refused or loses only what is wrong
 * in it. Reopening one in the editor is the pty tests' (session-*).
 */

#include "test.h"
#include "base/galloc.h"
#include "project/session.h"

static void testRoundTrip(void) {
  SessionFile files[2] = {{"/tmp/a project/main.c", 41, 8}, {"/tmp/a project/é util.h", 0, 0}};
  SessionPane panes[2] = {{1, 0, 0, 59, 38, 3, 2, 0}, {-1, 60, 0, 60, 38, 0, 0, 0}};
  Session s = {"/tmp/a project", 38, 120, 1, 1, files, 2, panes, 2};
  Session back;
  char *text = sessionFormat(&s);
  char *again;

  CHECK(text != NULL);
  CHECK_INT(sessionParse(text, &back), 0);
  CHECK_STR(back.root, "/tmp/a project");
  CHECK_INT(back.file_count, 2);
  CHECK_STR(back.files[0].path, "/tmp/a project/main.c");
  CHECK_INT(back.files[0].row, 41);
  CHECK_INT(back.files[0].col, 8);
  CHECK_INT(back.pane_count, 2);
  CHECK_INT(back.panes[0].file, 1);
  CHECK_INT(back.panes[1].file, -1);
  CHECK_INT(back.panes[1].origin_x, 60);
  CHECK_INT(back.active, 1);
  again = sessionFormat(&back);
  CHECK_STR(again, text);
  gfree(again);
  gfree(text);
  sessionFree(&back);
}

static void testRefused(void) {
  static const char *const texts[] = {
      "", "garbage\n", "narval-session 2\nroot /p\n", "narval-session 1\nfile 0 0 /p/a.c\n"};
  Session s;
  size_t i;
  for (i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) {
    CHECK_INT(sessionParse(texts[i], &s), -1);
    sessionFree(&s);
  }
}

static void testDamaged(void) {
  Session s;
  // CRLF, an unknown line, negative cursors, a pane on a file that isn't
  // there, and an active pane out of range.
  CHECK_INT(sessionParse("narval-session 1\r\nroot /p\r\nscreen 20 80\r\nlayout 9 7\r\n"
                         "later thing\r\nfile -4 x /p/bad.c\r\nfile -4 -1 /p/a.c\r\n"
                         "pane 5 0 0 80 20 0 0 0\r\npane 1 0 0 80\r\n",
                         &s),
            0);
  CHECK_STR(s.root, "/p");
  CHECK_INT(s.file_count, 2); // the bad line keeps its number
  CHECK_STR(s.files[1].path, "/p/a.c");
  CHECK_INT(s.files[1].row, 0);
  CHECK_INT(s.pane_count, 1);
  CHECK_INT(s.panes[0].file, -1);
  CHECK_INT(s.active, 0);
  CHECK_INT(s.mode, 0);
  sessionFree(&s);

  // Panes past the edge of their own screen: the files are kept.
  CHECK_INT(sessionParse("narval-session 1\nroot /p\nscreen 20 80\nfile 1 1 /p/a.c\n"
                         "pane 0 2147483647 0 80 20 0 0 0\n",
                         &s),
            0);
  CHECK_INT(s.file_count, 1);
  CHECK_INT(s.pane_count, 0);
  sessionFree(&s);
}

static void testFilePath(void) {
  char *a = sessionFilePath("/home/me/app");
  char *b = sessionFilePath("/work/app");
  char *again = sessionFilePath("/home/me/app");
  CHECK(a && b && again);
  CHECK_STR(a, again);
  CHECK(strcmp(a, b) != 0); // same name, another project
  CHECK(strstr(a, "/sessions/app-") != NULL);
  gfree(a);
  gfree(b);
  gfree(again);
}

int main(void) {
  testInit();
  testRoundTrip();
  testRefused();
  testDamaged();
  testFilePath();
  return testDone();
}
