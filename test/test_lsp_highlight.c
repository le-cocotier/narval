/**
 * @file test_lsp_highlight.c
 * @brief Unit tests for lsp_highlight.c: what a server's legend means, its columns in UTF-8 and UTF-16,
 * semantic tokens that outlive an edit, and how they are drawn over a rendered row
 */

#include "test.h"
#include "buffer/buffer.h"
#include "base/cJSON.h"
#include "base/galloc.h"
#include "core/data.h"
#include "lsp/lsp_highlight.h"

// The theme as real escape sequences: the drawing code reads them.
#define FN "\x1b[38;2;1;1;1m"
#define TY "\x1b[38;2;2;2;2m"
#define CM "\x1b[38;2;3;3;3m"
#define DF "\x1b[38;2;4;4;4m"
#define KW "\x1b[38;2;5;5;5m"
#define PA "\x1b[38;2;6;6;6m"
#define PR "\x1b[38;2;7;7;7m"
#define CO "\x1b[38;2;8;8;8m"
#define HL "\x1b[48;2;9;9;9m"
#define HW "\x1b[48;2;10;10;10m"
#define BG "\x1b[48;2;11;11;11m"
#define RST "\x1b[39m"
#define STRIKE "\x1b[9m"
#define UNSTRIKE "\x1b[29m"

extern EditorConfig E;

static void setTheme(void) {
  E.theme.COLOR_FUNCTION = (char *)FN;
  E.theme.COLOR_TYPE = (char *)TY;
  E.theme.COLOR_COMMENT = (char *)CM;
  E.theme.COLOR_DEFAULT = (char *)DF;
  E.theme.COLOR_KEYWORD = (char *)KW;
  E.theme.COLOR_PARAMETER = (char *)PA;
  E.theme.COLOR_PROPERTY = (char *)PR;
  E.theme.COLOR_CONSTANT = (char *)CO;
  E.theme.HIGHLIGHT_BACKGROUND = (char *)HL;
  E.theme.HIGHLIGHT_WRITE_BACKGROUND = (char *)HW;
  E.constantes.SEMANTIC_TOKENS = 1;
  E.constantes.DOCUMENT_HIGHLIGHT = 1;
}

static void testRoles(void) {
  CHECK_INT(lspTokenRoleForType("function"), LSP_TOKEN_FUNCTION);
  CHECK_INT(lspTokenRoleForType("method"), LSP_TOKEN_FUNCTION);
  CHECK_INT(lspTokenRoleForType("decorator"), LSP_TOKEN_FUNCTION);
  CHECK_INT(lspTokenRoleForType("parameter"), LSP_TOKEN_PARAMETER);
  CHECK_INT(lspTokenRoleForType("property"), LSP_TOKEN_PROPERTY);
  CHECK_INT(lspTokenRoleForType("macro"), LSP_TOKEN_CONSTANT);
  CHECK_INT(lspTokenRoleForType("enumMember"), LSP_TOKEN_CONSTANT);
  CHECK_INT(lspTokenRoleForType("struct"), LSP_TOKEN_TYPE);
  CHECK_INT(lspTokenRoleForType("namespace"), LSP_TOKEN_TYPE);
  CHECK_INT(lspTokenRoleForType("typeParameter"), LSP_TOKEN_TYPE);
  CHECK_INT(lspTokenRoleForType("variable"), LSP_TOKEN_DEFAULT);
  CHECK_INT(lspTokenRoleForType("keyword"), LSP_TOKEN_KEYWORD);
  CHECK_INT(lspTokenRoleForType("modifier"), LSP_TOKEN_KEYWORD);
  CHECK_INT(lspTokenRoleForType("comment"), LSP_TOKEN_COMMENT);
  // The syntax highlighter's, and what has no colour.
  CHECK_INT(lspTokenRoleForType("string"), LSP_TOKEN_NONE);
  CHECK_INT(lspTokenRoleForType("number"), LSP_TOKEN_NONE);
  CHECK_INT(lspTokenRoleForType("operator"), LSP_TOKEN_NONE);
  CHECK_INT(lspTokenRoleForType("unknown"), LSP_TOKEN_NONE);
  CHECK_INT(lspTokenRoleForType(NULL), LSP_TOKEN_NONE);
}

// clangd's answer: the legend maps its own numbers to roles, and "full" is an object.
static void testCapabilities(void) {
  LspClient lsp;
  cJSON *caps = cJSON_Parse(
      "{\"documentHighlightProvider\":true,\"semanticTokensProvider\":{"
      "\"legend\":{\"tokenTypes\":[\"variable\",\"parameter\",\"function\",\"unknown\",\"comment\"],"
      "\"tokenModifiers\":[\"declaration\",\"deprecated\"]},\"range\":false,\"full\":{\"delta\":true}}}");
  memset(&lsp, 0, sizeof(lsp));
  lspHighlightReadCapabilities(&lsp, caps);
  CHECK_INT(lsp.hl.document_highlight, 1);
  CHECK_INT(lsp.hl.tokens_full, 1);
  CHECK_INT(lsp.hl.tokens_range, 0);
  CHECK_INT(lsp.hl.token_type_count, 5);
  CHECK_INT(lsp.hl.token_roles[0], LSP_TOKEN_DEFAULT);
  CHECK_INT(lsp.hl.token_roles[1], LSP_TOKEN_PARAMETER);
  CHECK_INT(lsp.hl.token_roles[2], LSP_TOKEN_FUNCTION);
  CHECK_INT(lsp.hl.token_roles[3], LSP_TOKEN_NONE);
  CHECK_INT(lsp.hl.token_roles[4], LSP_TOKEN_COMMENT);
  CHECK_INT(lsp.hl.deprecated_mask, 2);
  cJSON_Delete(caps);

  // Nothing offered, and a server without a legend (its tokens mean nothing).
  caps = cJSON_Parse("{\"documentHighlightProvider\":false,\"semanticTokensProvider\":{\"full\":true}}");
  lspHighlightReadCapabilities(&lsp, caps);
  CHECK_INT(lsp.hl.document_highlight, 0);
  CHECK_INT(lsp.hl.tokens_full, 0);
  cJSON_Delete(caps);
  lspHighlightReadCapabilities(&lsp, NULL);
  CHECK_INT(lsp.hl.token_type_count, 0);

  // The client's own: it offers what it can draw.
  caps = lspHighlightTokensCapabilities();
  CHECK(cJSON_GetObjectItem(caps, "tokenTypes") != NULL);
  CHECK_INT(cJSON_IsTrue(cJSON_GetObjectItem(caps, "augmentsSyntaxTokens")), 1);
  cJSON_Delete(caps);
}

// "é" takes 2 UTF-8 bytes and 1 UTF-16 unit, the emoji 4 and 2.
static void testColumns(void) {
  Buffer *buf = testBufferFromText("\xC3\xA9\xF0\x9F\x98\x80x");
  const Row *row = &buf->row[0];
  CHECK_INT(row->size, 3);
  CHECK_INT(lspUnitsToIndex(row, 0, 1), 0);
  CHECK_INT(lspUnitsToIndex(row, 2, 1), 1);
  CHECK_INT(lspUnitsToIndex(row, 6, 1), 2);
  CHECK_INT(lspUnitsToIndex(row, 7, 1), 3);
  CHECK_INT(lspUnitsToIndex(row, 1, 0), 1);
  CHECK_INT(lspUnitsToIndex(row, 3, 0), 2);
  CHECK_INT(lspUnitsToIndex(row, 4, 0), 3);
  // Inside a character: it is taken whole. Past the end: the end.
  CHECK_INT(lspUnitsToIndex(row, 1, 1), 1);
  CHECK_INT(lspUnitsToIndex(row, 99, 1), 3);
  CHECK_INT(lspIndexToUnits(row, 2, 1), 6);
  CHECK_INT(lspIndexToUnits(row, 2, 0), 3);
  CHECK_INT(lspIndexToUnits(row, 3, 0), 4);
  bufferFree(buf);
}

static const char *const TEXT = "// \xC3\xA9\xF0\x9F\x98\x80 foo\nint add(int a, int b);";

static LspHighlightCaps testCaps(void) {
  LspHighlightCaps caps;
  memset(&caps, 0, sizeof(caps));
  caps.token_type_count = 3;
  caps.token_roles[0] = LSP_TOKEN_FUNCTION;
  caps.token_roles[1] = LSP_TOKEN_DEFAULT;
  caps.token_roles[2] = LSP_TOKEN_NONE; // a string
  caps.deprecated_mask = 2;
  return caps;
}

static void testDecode(void) {
  Buffer *buf = testBufferFromText(TEXT);
  const LspHighlightCaps caps = testCaps();
  LspToken *t;
  int n;
  cJSON *data;

  // In UTF-8 bytes, "foo" starts at byte 10 of the first row, after the
  // accent and the emoji; the second row is plain.
  data = cJSON_Parse("[0,10,3,0,2, 1,4,3,0,0, 0,8,1,1,0, 0,7,1,2,0]");
  n = lspDecodeSemanticTokens(&caps, 1, data, buf, &t);
  CHECK_INT(n, 3); // the string is the highlighter's
  if (n == 3) {
    CHECK_INT(t[0].line, 0);
    CHECK_INT(t[0].col, 6);
    CHECK_INT(t[0].len, 3);
    CHECK_INT(t[0].role, LSP_TOKEN_FUNCTION);
    CHECK_INT(t[0].strike, 1); // deprecated
    CHECK_INT(t[0].row_size, 9);
    CHECK_INT(t[1].line, 1);
    CHECK_INT(t[1].col, 4);
    CHECK_INT(t[1].strike, 0);
    CHECK_INT(t[2].col, 12);
    CHECK_INT(t[2].len, 1);
    CHECK_INT(t[2].role, LSP_TOKEN_DEFAULT);
    CHECK(t[0].hash != t[1].hash);
  }
  gfree(t);
  cJSON_Delete(data);

  // In UTF-16 units the same word is three characters earlier in the
  // server's count than in bytes: 7, not 10.
  data = cJSON_Parse("[0,7,3,0,0]");
  n = lspDecodeSemanticTokens(&caps, 0, data, buf, &t);
  CHECK_INT(n, 1);
  if (n == 1) {
    CHECK_INT(t[0].col, 6);
    CHECK_INT(t[0].len, 3);
  }
  gfree(t);
  cJSON_Delete(data);

  // A deprecated name of no role is still struck through.
  data = cJSON_Parse("[0,7,3,2,2]");
  n = lspDecodeSemanticTokens(&caps, 0, data, buf, &t);
  CHECK_INT(n, 1);
  if (n == 1) {
    CHECK_INT(t[0].role, LSP_TOKEN_NONE);
    CHECK_INT(t[0].strike, 1);
  }
  gfree(t);
  cJSON_Delete(data);

  // Rows past the end, an unknown type and a column past the row's end are
  // dropped without harm.
  data = cJSON_Parse("[5,0,3,0,0, 0,0,3,0,0]");
  CHECK_INT(lspDecodeSemanticTokens(&caps, 1, data, buf, &t), 0);
  gfree(t);
  cJSON_Delete(data);
  data = cJSON_Parse("[0,0,3,40,0, 1,500,3,0,0]");
  CHECK_INT(lspDecodeSemanticTokens(&caps, 1, data, buf, &t), 0);
  gfree(t);
  cJSON_Delete(data);

  // Not whole tokens, not numbers, not an array: refused, nothing leaks.
  data = cJSON_Parse("[0,10,3,0]");
  CHECK_INT(lspDecodeSemanticTokens(&caps, 1, data, buf, &t), -1);
  CHECK(t == NULL);
  cJSON_Delete(data);
  data = cJSON_Parse("[0,10,3,0,\"x\"]");
  CHECK_INT(lspDecodeSemanticTokens(&caps, 1, data, buf, &t), -1);
  cJSON_Delete(data);
  data = cJSON_Parse("[0,-1,3,0,0]");
  CHECK_INT(lspDecodeSemanticTokens(&caps, 1, data, buf, &t), -1);
  cJSON_Delete(data);
  data = cJSON_Parse("[0,99999999999,3,0,0]");
  CHECK_INT(lspDecodeSemanticTokens(&caps, 1, data, buf, &t), -1);
  cJSON_Delete(data);
  data = cJSON_Parse("{}");
  CHECK_INT(lspDecodeSemanticTokens(&caps, 1, data, buf, &t), -1);
  cJSON_Delete(data);
  CHECK_INT(lspDecodeSemanticTokens(&caps, 1, NULL, buf, &t), -1);
  bufferFree(buf);
}

// One token of row 0's "foo" in `text`'s buffer, as an answer for TEXT.
static Buffer *bufferWithStaleTokens(const char *text) {
  Buffer *answered = testBufferFromText(TEXT);
  Buffer *now = testBufferFromText(text);
  const LspHighlightCaps caps = testCaps();
  cJSON *data = cJSON_Parse("[0,10,3,0,0, 1,4,3,0,0, 0,8,1,1,0]");
  LspHighlightState *st = &answered->lsp_hl;
  st->tokens_count = lspDecodeSemanticTokens(&caps, 1, data, answered, &st->tokens);
  st->tokens_numrows = answered->numrows;
  st->tokens_seq = answered->edit_seq + 1;
  cJSON_Delete(data);
  // `now` is a later text: its edit_seq is past the one answered.
  now->edit_seq = answered->edit_seq + 5;
  now->lsp_hl = answered->lsp_hl;
  memset(&answered->lsp_hl, 0, sizeof(answered->lsp_hl));
  bufferFree(answered);
  return now;
}

static void testStaleTokens(void) {
  LspRowOverlay ov;
  Buffer *buf = bufferWithStaleTokens(TEXT);

  // The text it was answered for, in the editor's own seq: all of it is true.
  buf->edit_seq = 0;
  buf->lsp_hl.tokens_seq = 1;
  CHECK_INT(lspHighlightRowOverlay(buf, 0, 0, 100, 0, &ov), 1);
  CHECK_INT(ov.token_count, 1);
  CHECK_INT(ov.tokens[0].start, 6);
  CHECK_INT(ov.tokens[0].end, 9);
  CHECK_INT(lspHighlightRowOverlay(buf, 1, 0, 100, 0, &ov), 1);
  CHECK_INT(ov.token_count, 2);
  // Only what is in view.
  CHECK_INT(lspHighlightRowOverlay(buf, 1, 0, 6, 0, &ov), 1);
  CHECK_INT(ov.token_count, 1);
  bufferFree(buf);

  // The text was edited: typing before "foo" moves it by what the row grew.
  buf = bufferWithStaleTokens("// \xC3\xA9\xF0\x9F\x98\x80 xx foo\nint add(int a, int b);");
  CHECK_INT(lspHighlightRowOverlay(buf, 0, 0, 100, 0, &ov), 1);
  CHECK_INT(ov.token_count, 1);
  CHECK_INT(ov.tokens[0].start, 9);
  CHECK_INT(ov.tokens[0].end, 12);
  // The other row did not change: its tokens stay.
  CHECK_INT(lspHighlightRowOverlay(buf, 1, 0, 100, 0, &ov), 1);
  CHECK_INT(ov.token_count, 2);
  bufferFree(buf);

  // The word was replaced by another of the same length: not "foo" any
  // more, so not coloured as it was.
  buf = bufferWithStaleTokens("// \xC3\xA9\xF0\x9F\x98\x80 bar\nint add(int a, int b);");
  CHECK_INT(lspHighlightRowOverlay(buf, 0, 0, 100, 0, &ov), 0);
  bufferFree(buf);

  // A row inserted above moves everything down by one: the tokens follow.
  buf = bufferWithStaleTokens("new\n" "// \xC3\xA9\xF0\x9F\x98\x80 foo\nint add(int a, int b);");
  CHECK_INT(lspHighlightRowOverlay(buf, 0, 0, 100, 0, &ov), 0);
  CHECK_INT(lspHighlightRowOverlay(buf, 1, 0, 100, 0, &ov), 1);
  CHECK_INT(ov.tokens[0].start, 6);
  CHECK_INT(lspHighlightRowOverlay(buf, 2, 0, 100, 0, &ov), 1);
  CHECK_INT(ov.token_count, 2);
  bufferFree(buf);

  // The same, with a row also changed: only what still matches is drawn.
  buf = bufferWithStaleTokens("new\n" "// \xC3\xA9\xF0\x9F\x98\x80 foo\nint sub(int a, int b);");
  CHECK_INT(lspHighlightRowOverlay(buf, 2, 0, 100, 0, &ov), 1);
  CHECK_INT(ov.token_count, 1); // "a" is where it was; "add" is not there
  CHECK_INT(ov.tokens[0].start, 12);
  bufferFree(buf);

  // Switched off in the settings: nothing.
  buf = bufferWithStaleTokens(TEXT);
  E.constantes.SEMANTIC_TOKENS = 0;
  CHECK_INT(lspHighlightRowOverlay(buf, 0, 0, 100, 0, &ov), 0);
  E.constantes.SEMANTIC_TOKENS = 1;
  bufferFree(buf);
}

static void testMarks(void) {
  Buffer *buf = testBufferFromText("\xC3\xA9 x = x + 1;\nx++;\nint y;");
  LspHighlightState *st = &buf->lsp_hl;
  LspRowOverlay ov;
  LspMark *marks;
  cJSON *result = cJSON_Parse(
      "[{\"range\":{\"start\":{\"line\":1,\"character\":0},\"end\":{\"line\":1,\"character\":1}},\"kind\":2},"
      "{\"range\":{\"start\":{\"line\":0,\"character\":6},\"end\":{\"line\":0,\"character\":7}},\"kind\":3},"
      "{\"range\":{\"start\":{\"line\":0,\"character\":3},\"end\":{\"line\":0,\"character\":4}},\"kind\":1},"
      "{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":1,\"character\":1}}}]");
  int n = lspDecodeHighlights(1, result, buf, &marks);
  CHECK_INT(n, 3); // the one over two rows is not drawn
  if (n == 3) {
    CHECK_INT(marks[0].line, 0); // sorted
    CHECK_INT(marks[0].col, 2);  // byte 3, after the 2-byte "é" and the blank
    CHECK_INT(marks[0].write, 0);
    CHECK_INT(marks[1].col, 5);
    CHECK_INT(marks[1].write, 1);
    CHECK_INT(marks[2].line, 1);
  }
  st->marks = marks;
  st->marks_count = n;
  st->marks_seq = buf->edit_seq + 1;
  cJSON_Delete(result);

  CHECK_INT(lspHighlightRowOverlay(buf, 0, 0, 100, 1, &ov), 1);
  CHECK_INT(ov.mark_count, 2);
  CHECK_INT(ov.marks[1].write, 1);
  CHECK_INT(lspHighlightRowOverlay(buf, 2, 0, 100, 1, &ov), 0);
  // Not in the buffer the active pane shows, or for older text.
  CHECK_INT(lspHighlightRowOverlay(buf, 0, 0, 100, 0, &ov), 0);
  st->marks_seq = buf->edit_seq;
  CHECK_INT(lspHighlightRowOverlay(buf, 0, 0, 100, 1, &ov), 0);
  st->marks_seq = buf->edit_seq + 1;
  E.constantes.DOCUMENT_HIGHLIGHT = 0;
  CHECK_INT(lspHighlightRowOverlay(buf, 0, 0, 100, 1, &ov), 0);
  E.constantes.DOCUMENT_HIGHLIGHT = 1;

  // UTF-16: the accent is one unit.
  result = cJSON_Parse(
      "[{\"range\":{\"start\":{\"line\":0,\"character\":2},\"end\":{\"line\":0,\"character\":3}}}]");
  n = lspDecodeHighlights(0, result, buf, &marks);
  CHECK_INT(n, 1);
  if (n == 1)
    CHECK_INT(marks[0].col, 2);
  gfree(marks);
  cJSON_Delete(result);
  // null is no uses; anything else is not an answer.
  result = cJSON_Parse("null");
  CHECK_INT(lspDecodeHighlights(1, result, buf, &marks), 0);
  cJSON_Delete(result);
  result = cJSON_Parse("{}");
  CHECK_INT(lspDecodeHighlights(1, result, buf, &marks), -1);
  cJSON_Delete(result);
  bufferFree(buf);
}

// Draws one overlay over `rendered`, as editorDrawPane() does.
static char *apply(const char *rendered, const int with_nul, const int first, const int lead_pad,
                   const LspRowOverlay *ov, const int *hint_at, const int hint_n,
                   const char *row_bg, const int selected) {
  int len = 0;
  return lspHighlightApplyOverlay(rendered, (int)strlen(rendered) + with_nul, first, lead_pad, ov,
                                  hint_at, hint_n, row_bg, selected, &len);
}

static void addToken(LspRowOverlay *ov, const int start, const int end, const int role,
                     const int strike) {
  ov->tokens[ov->token_count].start = start;
  ov->tokens[ov->token_count].end = end;
  ov->tokens[ov->token_count].role = (unsigned char)role;
  ov->tokens[ov->token_count].strike = (unsigned char)strike;
  ov->token_count++;
}

static void addMark(LspRowOverlay *ov, const int start, const int end, const int write) {
  ov->marks[ov->mark_count].start = start;
  ov->marks[ov->mark_count].end = end;
  ov->marks[ov->mark_count].write = write;
  ov->mark_count++;
}

static void checkApplied(const char *name, char *out, const char *expected) {
  const char *p;
  if (!out || strcmp(out, expected) != 0) {
    fprintf(stderr, "%s: got \"", name);
    for (p = out ? out : "(null)"; *p; p++) {
      if (*p == '\x1b')
        fputs("\\e", stderr);
      else
        fputc(*p, stderr);
    }
    fprintf(stderr, "\"\n");
    test_failures++;
  }
  gfree(out);
}

static void testApply(void) {
  LspRowOverlay ov;
  int hint_at[2];

  // Plain text: the token's colour, then the row's own after it.
  memset(&ov, 0, sizeof(ov));
  addToken(&ov, 0, 3, LSP_TOKEN_FUNCTION, 0);
  checkApplied("plain", apply("foo(bar)", 0, 0, 0, &ov, NULL, 0, BG, 0), FN "foo" DF "(bar)");

  // Through the syntax highlighter's colours: they are kept out of the
  // token, and the last one comes back after it.
  checkApplied("highlighted",
               apply(DF "foo" RST DF "(" RST, 1, 0, 0, &ov, NULL, 0, BG, 0),
               DF FN "foo" DF "(" RST);

  // A comment the highlighter already draws is left alone; inactive code
  // clangd calls a comment is drawn as one.
  memset(&ov, 0, sizeof(ov));
  addToken(&ov, 0, 6, LSP_TOKEN_COMMENT, 0);
  checkApplied("comment", apply(CM "// foo" RST, 0, 0, 0, &ov, NULL, 0, BG, 0), CM "// foo" RST);
  checkApplied("inactive", apply(DF "int x;" RST, 0, 0, 0, &ov, NULL, 0, BG, 0),
               DF CM "int x;" RST);
  // Words the highlighter draws differently inside a comment keep their colour.
  checkApplied("comment words", apply(CM "// " KW "@a" CM "b" RST, 0, 0, 0, &ov, NULL, 0, BG, 0),
               CM "// " KW "@a" CM "b" RST);

  // Marks: the background, the write one for an assignment, the row's own after.
  memset(&ov, 0, sizeof(ov));
  addMark(&ov, 1, 3, 0);
  checkApplied("mark", apply("abcd", 0, 0, 0, &ov, NULL, 0, BG, 0), "a" HL "bc" BG "d");
  checkApplied("mark, terminal background", apply("abcd", 0, 0, 0, &ov, NULL, 0, NULL, 0),
               "a" HL "bc" "\x1b[49m" "d");
  memset(&ov, 0, sizeof(ov));
  addMark(&ov, 2, 4, 1);
  checkApplied("write mark to the end of the row", apply("abcd", 0, 0, 0, &ov, NULL, 0, BG, 0),
               "ab" HW "cd" BG);
  // Under a selection (reverse video) the background would hide it.
  checkApplied("selected", apply("abcd", 0, 0, 0, &ov, NULL, 0, BG, 1), "abcd");

  // Deprecated: struck through, and no more once the name ends.
  memset(&ov, 0, sizeof(ov));
  addToken(&ov, 0, 2, LSP_TOKEN_NONE, 1);
  checkApplied("strike", apply("abcd", 0, 0, 0, &ov, NULL, 0, BG, 0), STRIKE "ab" UNSTRIKE "cd");

  // Scrolled: the row starts at character 5, after two blanks of padding
  // for a wide character cut by the edge; and a NUL ends it (what
  // highlight_line() counts in its length).
  memset(&ov, 0, sizeof(ov));
  addToken(&ov, 5, 8, LSP_TOKEN_PARAMETER, 0);
  checkApplied("scrolled", apply("  bar", 1, 5, 2, &ov, NULL, 0, BG, 0), "  " PA "bar" DF);

  // Characters, not bytes: "é" is one.
  memset(&ov, 0, sizeof(ov));
  addToken(&ov, 1, 2, LSP_TOKEN_TYPE, 0);
  checkApplied("utf-8", apply("\xC3\xA9" "a" "\xC3\xA9", 0, 0, 0, &ov, NULL, 0, BG, 0),
               "\xC3\xA9" TY "a" DF "\xC3\xA9");

  // An inlay hint ("n:" before the third character, drawn as output.c's
  // spliceInlayHints() does) is not part of the row: it doesn't count, and
  // the marks' background stops before it and starts again after.
  memset(&ov, 0, sizeof(ov));
  addMark(&ov, 0, 3, 0);
  addToken(&ov, 2, 3, LSP_TOKEN_PARAMETER, 0);
  hint_at[0] = 2;
  checkApplied("hint",
               apply(DF "f" RST DF "(" RST CM "\x1b[3m" "n:" "\x1b[23m" RST DF "x" RST DF ")" RST, 0,
                     0, 0, &ov, hint_at, 1, BG, 0),
               DF HL "f" RST DF "(" RST BG CM "\x1b[3m" "n:" "\x1b[23m" RST DF HL PA "x" BG DF ")" RST);
  // The hint the layout didn't have room for is not there to be skipped.
  checkApplied("hint clipped", apply("abc", 0, 0, 0, &ov, hint_at, 1, BG, 0),
               HL "ab" PA "c" BG DF);

  // Nothing to draw: the row as it is.
  memset(&ov, 0, sizeof(ov));
  checkApplied("empty", apply("abc", 0, 0, 0, &ov, NULL, 0, BG, 0), "abc");
}

int main(void) {
  testInit();
  setTheme();
  testRoles();
  testCapabilities();
  testColumns();
  testDecode();
  testStaleTokens();
  testMarks();
  testApply();
  return testDone();
}
