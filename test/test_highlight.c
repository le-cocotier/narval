/**
 * @file test_highlight.c
 * @brief Unit tests for syntax_highlighter.c: words colored inside comments
 * (syntax-add-comment-word)
 */

#include "test.h"
#include "buffer/buffer.h"
#include "base/galloc.h"
#include "buffer/syntax_highlighter.h"
#include "core/data.h"

// Distinct, readable stand-ins for the theme's escape sequences.
#define KW "<kw>"
#define TY "<ty>"
#define CM "<cm>"
#define DF "<df>"

extern EditorConfig E;

static LanguageSyntax lang;

// The highlighted row with the reset sequence taken out.
static char *render(const char *text) {
  Buffer *buf = testBufferFromText(text);
  int len;
  char *out = highlight_line(&buf->row[0], &len, 0, 200, &lang);
  char *src;
  char *dst;
  const char *reset = COLOR_RESET;
  bufferFree(buf);
  for (src = dst = out; *src;) {
    if (!strncmp(src, reset, strlen(reset)))
      src += strlen(reset);
    else
      *dst++ = *src++;
  }
  *dst = '\0';
  return out;
}

static void check(const char *text, const char *expected) {
  char *out = render(text);
  CHECK_STR(out, expected);
  gfree(out);
}

// The row `a "bc" d` from its fourth column on: the string's opening quote
// is off the edge.
static void checkScrolledString(void) {
  Buffer *buf = testBufferFromText("a \"bc\" d");
  int len;
  char *out;
  syntaxHighlighterSeed(0);
  out = highlight_line(&buf->row[0], &len, 3, 200, &lang);
  CHECK_STR(out, DF COLOR_RESET "<st>bc\"" COLOR_RESET " " DF "d" COLOR_RESET);
  gfree(out);
  bufferFree(buf);
}

int main(void) {
  testInit();
  E.theme.COLOR_KEYWORD = (char *)KW;
  E.theme.COLOR_TYPE = (char *)TY;
  E.theme.COLOR_COMMENT = (char *)CM;
  E.theme.COLOR_DEFAULT = (char *)DF;
  strcpy(lang.extension, "c");
  strcpy(lang.line_comment, "//");
  strcpy(lang.block_comment_open, "/*");
  strcpy(lang.block_comment_close, "*/");

  // Nothing registered: one comment color.
  syntaxHighlighterSeed(0);
  check("/* @brief x */", CM "/* @brief x */");

  CHECK_INT(syntaxAddCommentWord("c", "@brief", TOKEN_KEYWORD, -1), 1);
  CHECK_INT(syntaxAddCommentWord("c", "@param", TOKEN_KEYWORD, TOKEN_TYPE), 1);
  CHECK_INT(syntaxAddCommentWord("h", "@return", TOKEN_KEYWORD, -1), 1);

  syntaxHighlighterSeed(0);
  check("/* @brief Adds. */", CM "/* " KW "@brief" CM " Adds. */");
  // Continuing a block comment, and the word after @param.
  syntaxHighlighterSeed(1);
  check(" * @param count how many", " " CM "* " KW "@param" " " TY "count" CM " how many");
  syntaxHighlighterSeed(1);
  check(" * @param[in] n */", " " CM "* " KW "@param[in]" " " TY "n" CM " */");
  // Line comments too; whole words only; another extension's words aren't.
  syntaxHighlighterSeed(0);
  check("// @brief @briefly @return", CM "// " KW "@brief" CM " @briefly @return");
  syntaxHighlighterSeed(0);
  check("/* @param */", CM "/* " KW "@param" " " TY CM "*/");

  syntaxFreeCommentWords();

  // Spans (syntax-add-span), as the markdown package sets them up.
  memset(&lang, 0, sizeof(lang));
  strcpy(lang.extension, "md");
  strcpy(lang.spans[0].open, "**");
  strcpy(lang.spans[0].close, "**");
  lang.spans[0].role = TOKEN_BOLD;
  strcpy(lang.spans[1].open, "*");
  strcpy(lang.spans[1].close, "*");
  lang.spans[1].role = TOKEN_ITALIC;
  lang.num_spans = 2;
  syntaxHighlighterSeed(0);
  check("a **b c** d", DF "a " CM "**" DF "\x1b[1m" "b c" "\x1b[22m" CM "**" " " DF "d");
  check("*x*.", CM "*" DF "\x1b[3m" "x" "\x1b[23m" CM "*" DF ".");
  // Not emphasis: blanks inside the markers, a word character outside
  // them, or no closing marker on the row.
  check("a * b *", DF "a " DF "* " DF "b " DF "*");
  check("x*y*", DF "x" DF "*" DF "y" DF "*");
  check("**open", DF "*" DF "*" DF "open");

  // A string whose opening quote is scrolled off the left edge: the quote is
  // not printed (it used to be, and every column after it was one off).
  memset(&lang, 0, sizeof(lang));
  strcpy(lang.extension, "c");
  lang.quote_chars[0] = '"';
  lang.num_quote_chars = 1;
  E.theme.COLOR_STRING = (char *)"<st>";
  checkScrolledString();

  return testDone();
}
