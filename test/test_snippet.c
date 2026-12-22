/**
 * @file test_snippet.c
 * @brief Unit tests for snippets (snippet.c): the parser, inserting one, and tabbing through its stops while the
 * text around them is edited.
 */

#include "test.h"
#include "base/galloc.h"
#include "base/utf8.h"
#include "buffer/buffer.h"
#include "buffer/buffer_internal.h"
#include "buffer/snippet.h"

#define CHECK_TEXT(buf, expected)                                              \
  do {                                                                         \
    char *t_ = testBufferText(buf);                                            \
    CHECK_STR(t_, expected);                                                   \
    gfree(t_);                                                                 \
  } while (0)

// Parses `src`; the text and each stop are checked by the caller. The snippet is freed by the caller.
static Snippet parse(const char *src, const char *indent, const SnippetVars *vars) {
  Snippet s;
  int ok = snippetParse(src, indent, vars, &s);
  CHECK_INT(ok, 1);
  return s;
}

static void checkStop(const Snippet *s, const int i, const int number, const int start, const int end) {
  if (i >= s->count) {
    CHECK(i < s->count);
    return;
  }
  CHECK_INT(s->stops[i].number, number);
  CHECK_INT(s->stops[i].start, start);
  CHECK_INT(s->stops[i].end, end);
}

/***********************************************************************************************************************
 *                                                 parsing
 **********************************************************************************************************************/

static void testPlainStops(void) {
  Snippet s = parse("foo($1, $2)$0", NULL, NULL);
  CHECK_STR(s.text, "foo(, )");
  CHECK_INT(s.length, 7);
  CHECK_INT(s.count, 3);
  checkStop(&s, 0, 1, 4, 4);
  checkStop(&s, 1, 2, 6, 6);
  checkStop(&s, 2, 0, 7, 7);
  snippetFree(&s);
}

static void testNoStopEndsAfterText(void) {
  Snippet s = parse("plain", NULL, NULL);
  CHECK_STR(s.text, "plain");
  CHECK_INT(s.count, 1);
  checkStop(&s, 0, 0, 5, 5);
  snippetFree(&s);
}

static void testExplicitFinalStop(void) {
  Snippet s = parse("a$0b", NULL, NULL);
  CHECK_STR(s.text, "ab");
  CHECK_INT(s.count, 1);
  checkStop(&s, 0, 0, 1, 1);
  snippetFree(&s);
}

static void testPlaceholders(void) {
  Snippet s = parse("for (${1:i} = 0; $1 < ${2:n}; ${3})", NULL, NULL);
  CHECK_STR(s.text, "for (i = 0; i < n; )");
  CHECK_INT(s.count, 4);
  checkStop(&s, 0, 1, 5, 6);  // the mirror is plain text
  checkStop(&s, 1, 2, 16, 17);
  checkStop(&s, 2, 3, 19, 19);
  checkStop(&s, 3, 0, 20, 20);
  snippetFree(&s);
}

static void testTabOrderIsByNumber(void) {
  Snippet s = parse("$2-$1-$3", NULL, NULL);
  CHECK_STR(s.text, "--");
  checkStop(&s, 0, 1, 1, 1);
  checkStop(&s, 1, 2, 0, 0);
  checkStop(&s, 2, 3, 2, 2);
  checkStop(&s, 3, 0, 2, 2);
  snippetFree(&s);
}

static void testNested(void) {
  Snippet s = parse("${1:a ${2:b}}!", NULL, NULL);
  CHECK_STR(s.text, "a b!");
  CHECK_INT(s.count, 3);
  checkStop(&s, 0, 1, 0, 3);
  checkStop(&s, 1, 2, 2, 3);
  checkStop(&s, 2, 0, 4, 4);
  snippetFree(&s);
}

static void testChoiceTakesTheFirst(void) {
  Snippet s = parse("x ${1|one,two,three|} y", NULL, NULL);
  CHECK_STR(s.text, "x one y");
  checkStop(&s, 0, 1, 2, 5);
  snippetFree(&s);
}

static void testEscapes(void) {
  Snippet s = parse("\\$1 \\} \\\\ $", NULL, NULL);
  CHECK_STR(s.text, "$1 } \\ $");
  CHECK_INT(s.count, 1);
  snippetFree(&s);
}

static void testPlaceholderWithEscapedBrace(void) {
  Snippet s = parse("${1:a\\}b}", NULL, NULL);
  CHECK_STR(s.text, "a}b");
  checkStop(&s, 0, 1, 0, 3);
  snippetFree(&s);
}

static void testMirrorCopiesThePlaceholder(void) {
  Snippet s = parse("${1:x} = $1; ${1:ignored}", NULL, NULL);
  CHECK_STR(s.text, "x = x; x");
  CHECK_INT(s.count, 2);
  checkStop(&s, 0, 1, 0, 1);
  snippetFree(&s);
}

static void testVariables(void) {
  SnippetVars vars = {"main.c", "/home/me/src/main.c", "/home/me/src"};
  Snippet s = parse("$TM_FILENAME ${TM_FILEPATH} ${TM_DIRECTORY} ${TM_FILENAME_BASE}", NULL, &vars);
  CHECK_STR(s.text, "main.c /home/me/src/main.c /home/me/src main");
  snippetFree(&s);
  s = parse("<$NOPE|${NOPE:fallback}|${TM_FILENAME:ignored}>", NULL, &vars);
  CHECK_STR(s.text, "<|fallback|main.c>");
  snippetFree(&s);
  s = parse("$TM_FILENAME.", NULL, NULL);
  CHECK_STR(s.text, "."); // nothing to give: empty
  snippetFree(&s);
}

static void testTransformIsAnEmptyStop(void) {
  Snippet s = parse("a${1/(.*)/${1:/upcase}/}b", NULL, NULL);
  CHECK_STR(s.text, "ab");
  checkStop(&s, 0, 1, 1, 1);
  snippetFree(&s);
}

static void testIndentAfterNewlines(void) {
  Snippet s = parse("if (${1:c}) {\n\t$0\n}", "  ", NULL);
  CHECK_STR(s.text, "if (c) {\n  \t\n  }");
  CHECK_INT(s.count, 2);
  checkStop(&s, 0, 1, 4, 5);
  checkStop(&s, 1, 0, 12, 12); // characters, newlines included
  snippetFree(&s);
}

static void testUtf8CountsCharacters(void) {
  Snippet s = parse("\xc3\xa9${1:\xc3\xbc\xc3\xbc}", NULL, NULL);
  CHECK_INT(s.length, 3);
  checkStop(&s, 0, 1, 1, 3);
  snippetFree(&s);
}

static void testTooDeepFails(void) {
  Snippet s;
  CHECK_INT(snippetParse("${1:${2:${3:${4:${5:${6:${7:${8:${9:${10:x}}}}}}}}}}", NULL, NULL, &s), 0);
}

/***********************************************************************************************************************
 *                                                 inserting and tabbing
 **********************************************************************************************************************/

static void typeChar(Buffer *buf, const char *c) {
  Utf8Char ch;
  memset(&ch, 0, sizeof(ch));
  utf8CreateChar((const unsigned char *)c, &ch);
  snippetReplaceSelection(buf);
  bufferRowInsertChar(buf, &buf->row[buf->y], buf->x, &ch);
  undoRecord(buf, UNDO_INSERT_CHAR, buf->y, buf->x, ch);
  buf->x++;
}

static void testInsertSelectsFirstStop(void) {
  Buffer *buf = testBufferFromText("");
  CHECK_INT(snippetInsert(buf, 0, 0, 0, 0, "foo(${1:a}, ${2:b})$0"), 1);
  CHECK_TEXT(buf, "foo(a, b)");
  CHECK_INT(snippetActive(buf), 1);
  CHECK_INT(buf->mark_active, 1);
  CHECK_INT(buf->mark_x, 4);
  CHECK_INT(buf->x, 5);
  CHECK_INT(buf->y, 0);

  CHECK_INT(snippetHandleKey(buf, "TAB"), 1);
  CHECK_INT(buf->mark_x, 7);
  CHECK_INT(buf->x, 8);

  CHECK_INT(snippetHandleKey(buf, "SHIFT-TAB"), 1);
  CHECK_INT(buf->mark_x, 4);
  CHECK_INT(buf->x, 5);

  CHECK_INT(snippetHandleKey(buf, "TAB"), 1);
  CHECK_INT(snippetHandleKey(buf, "TAB"), 1); // onto $0: the session ends
  CHECK_INT(snippetActive(buf), 0);
  CHECK_INT(buf->mark_active, 0);
  CHECK_INT(buf->x, 9);
  CHECK_INT(snippetHandleKey(buf, "TAB"), 0); // TAB is TAB again
  CHECK_TEXT(buf, "foo(a, b)");
  bufferFree(buf);
}

static void testTypingReplacesThePlaceholderAndMovesTheStops(void) {
  Buffer *buf = testBufferFromText("");
  snippetInsert(buf, 0, 0, 0, 0, "foo(${1:a}, ${2:b})$0");
  typeChar(buf, "X"); // replaces the selected "a"
  typeChar(buf, "Y");
  typeChar(buf, "Z");
  CHECK_TEXT(buf, "foo(XYZ, b)");
  CHECK_INT(snippetHandleKey(buf, "TAB"), 1);
  CHECK_INT(buf->mark_x, 9);
  CHECK_INT(buf->x, 10);
  CHECK_INT(buf->mark_active, 1);
  typeChar(buf, "q");
  CHECK_TEXT(buf, "foo(XYZ, q)");
  CHECK_INT(snippetHandleKey(buf, "TAB"), 1); // $0, after the ")"
  CHECK_INT(buf->x, 11);
  CHECK_INT(snippetActive(buf), 0);
  bufferFree(buf);
}

static void testBackspaceDeletesThePlaceholder(void) {
  Buffer *buf = testBufferFromText("");
  snippetInsert(buf, 0, 0, 0, 0, "f(${1:arg})");
  CHECK_INT(snippetReplaceSelection(buf), 1);
  CHECK_TEXT(buf, "f()");
  CHECK_INT(buf->x, 2);
  CHECK_INT(buf->mark_active, 0);
  CHECK_INT(snippetReplaceSelection(buf), 0); // nothing selected any more
  bufferFree(buf);
}

static void testLeavingTheStopEndsTheSession(void) {
  Buffer *buf = testBufferFromText("");
  snippetInsert(buf, 0, 0, 0, 0, "foo(${1:a}, ${2:b})");
  buf->x = 0;
  buf->mark_active = 0;
  CHECK_INT(snippetHandleKey(buf, "TAB"), 0);
  CHECK_INT(snippetActive(buf), 0);
  bufferFree(buf);
}

static void testUndoEndsTheSession(void) {
  Buffer *buf = testBufferFromText("");
  snippetInsert(buf, 0, 0, 0, 0, "foo(${1:a}, ${2:b})");
  bufferUndo(buf);
  CHECK_TEXT(buf, "");
  CHECK_INT(snippetHandleKey(buf, "TAB"), 0);
  CHECK_INT(snippetActive(buf), 0);
  bufferFree(buf);
}

// Undo, then typing before any TAB: the stops must not be re-synced with a text they no longer describe.
static void testUndoThenTypingDoesNotRevive(void) {
  Buffer *buf = testBufferFromText("");
  snippetInsert(buf, 0, 0, 0, 0, "foo(${1:a}, ${2:b})$0");
  typeChar(buf, "X");
  typeChar(buf, "Y");
  typeChar(buf, "Z");
  bufferUndo(buf); // the typing (and the deleted placeholder)
  CHECK_INT(snippetActive(buf), 0);
  typeChar(buf, "Q");
  CHECK_INT(snippetHandleKey(buf, "TAB"), 0);
  bufferFree(buf);
}

static void testInsertIsOneUndoStep(void) {
  Buffer *buf = testBufferFromText("pri");
  CHECK_INT(snippetInsert(buf, 0, 0, 0, 3, "printf(${1:fmt})"), 1);
  CHECK_TEXT(buf, "printf(fmt)");
  bufferUndo(buf);
  CHECK_TEXT(buf, "pri");
  snippetEnd();
  bufferFree(buf);
}

static void testIndentFollowsTheLine(void) {
  Buffer *buf = testBufferFromText("  ");
  snippetInsert(buf, 0, 2, 0, 2, "if (${1:c}) {\n\t$0\n}");
  CHECK_TEXT(buf, "  if (c) {\n  \t\n  }");
  CHECK_INT(buf->y, 0);
  CHECK_INT(buf->x, 7);
  CHECK_INT(snippetHandleKey(buf, "TAB"), 1);
  CHECK_INT(buf->y, 1);
  CHECK_INT(buf->x, 3);
  CHECK_INT(snippetActive(buf), 0);
  bufferFree(buf);
}

static void testNoStopLeavesTheCursorAfterTheText(void) {
  Buffer *buf = testBufferFromText("x ");
  CHECK_INT(snippetInsert(buf, 0, 2, 0, 2, "done\nnext"), 1);
  CHECK_TEXT(buf, "x done\nnext");
  CHECK_INT(buf->y, 1);
  CHECK_INT(buf->x, 4);
  CHECK_INT(snippetActive(buf), 0);
  bufferFree(buf);
}

static void testStopsFollowEditsElsewhere(void) {
  Buffer *buf = testBufferFromText("");
  snippetInsert(buf, 0, 0, 0, 0, "a${1:b}c${2:d}"); // "abcd"
  CHECK_INT(E.snippet.stops[0].start.col, 1);
  CHECK_INT(E.snippet.stops[1].start.col, 3);
  bufferApplyTextEdit(buf, 0, 0, 0, 0, "XX"); // before everything
  CHECK_INT(E.snippet.stops[0].start.col, 3);
  CHECK_INT(E.snippet.stops[1].start.col, 5);
  CHECK_INT(E.snippet.stops[1].end.col, 6);
  bufferDeleteRegion(buf, 0, 0, 0, 2);
  CHECK_INT(E.snippet.stops[0].start.col, 1);
  CHECK_INT(E.snippet.stops[1].start.col, 3);
  bufferApplyTextEdit(buf, 0, 4, 0, 4, "\nnew"); // after the last stop, splitting the line
  CHECK_INT(E.snippet.stops[1].end.row, 0); // text added right after a stop isn't part of it
  CHECK_INT(E.snippet.stops[1].end.col, 4);
  CHECK_INT(E.snippet.stops[2].start.row, 1); // but $0, there, is pushed on
  CHECK_INT(E.snippet.stops[2].start.col, 3);
  snippetEnd();
  bufferFree(buf);
}

static void testEditsAbovePushStopsDown(void) {
  Buffer *buf = testBufferFromText("top\n");
  snippetInsert(buf, 1, 0, 1, 0, "f(${1:a})");
  bufferApplyTextEdit(buf, 0, 3, 0, 3, "\nmore");
  CHECK_INT(E.snippet.stops[0].start.row, 2);
  CHECK_INT(E.snippet.stops[0].start.col, 2);
  snippetEnd();
  bufferFree(buf);
}

static void testVariablesFromTheBuffer(void) {
  Buffer *buf = testBufferFromText("");
  buf->fullname = stringToUtf8((unsigned char *)"/tmp/dir/main.c");
  snippetInsert(buf, 0, 0, 0, 0, "// $TM_FILENAME in $TM_DIRECTORY");
  CHECK_TEXT(buf, "// main.c in /tmp/dir");
  bufferFree(buf);
}

static void testReadOnlyIsRefused(void) {
  Buffer *buf = testBufferFromText("abc");
  buf->state = READ_ONLY;
  CHECK_INT(snippetInsert(buf, 0, 0, 0, 0, "x${1}"), 0);
  CHECK_TEXT(buf, "abc");
  CHECK_INT(snippetActive(buf), 0);
  bufferFree(buf);
}

static void testNextAndPrevWithoutASession(void) {
  Buffer *buf = testBufferFromText("abc");
  snippetEnd();
  CHECK_INT(snippetNext(buf), 0);
  CHECK_INT(snippetPrev(buf), 0);
  bufferFree(buf);
}

int main(void) {
  testInit();
  testPlainStops();
  testNoStopEndsAfterText();
  testExplicitFinalStop();
  testPlaceholders();
  testTabOrderIsByNumber();
  testNested();
  testChoiceTakesTheFirst();
  testEscapes();
  testPlaceholderWithEscapedBrace();
  testMirrorCopiesThePlaceholder();
  testVariables();
  testTransformIsAnEmptyStop();
  testIndentAfterNewlines();
  testUtf8CountsCharacters();
  testTooDeepFails();
  testInsertSelectsFirstStop();
  testTypingReplacesThePlaceholderAndMovesTheStops();
  testBackspaceDeletesThePlaceholder();
  testLeavingTheStopEndsTheSession();
  testUndoEndsTheSession();
  testUndoThenTypingDoesNotRevive();
  testInsertIsOneUndoStep();
  testIndentFollowsTheLine();
  testNoStopLeavesTheCursorAfterTheText();
  testStopsFollowEditsElsewhere();
  testEditsAbovePushStopsDown();
  testVariablesFromTheBuffer();
  testReadOnlyIsRefused();
  testNextAndPrevWithoutASession();
  snippetEnd();
  return testDone();
}
