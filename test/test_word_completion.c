/**
 * @file test_word_completion.c
 * @brief Unit tests for completion from the words of the open buffers and
 * the project (word_index.c, word_completion.c)
 */

#include "test.h"
#include "base/galloc.h"
#include "lsp/lsp_ui.h"
#include "lsp/word_completion.h"
#include "project/word_index.h"

static void freeBuffer(Buffer *b) {
  int i;
  for (i = 0; i < b->numrows; i++) {
    gfree(b->row[i].characters);
    gfree(b->row[i].attrs);
  }
  gfree(b->row);
  gfree(b);
}

static int has(const WordPicker *p, const char *word) {
  int i;
  for (i = 0; i < p->count; i++)
    if (strcmp(p->items[i].word, word) == 0)
      return 1;
  return 0;
}

static void testIndexAndRanking(void) {
  WordPicker p;
  const char *text = "static int parse_args(int argc) { return parse_args_inner(argc); }\n"
                     "int parse_args_inner(int n); // parse the args, parse_args again\n"
                     "x = 12345; ab; __attribute__\n";
  wordIndexReset();
  wordIndexAddText(text, strlen(text));

  wordPickerInit(&p, "par", 16);
  wordIndexOffer(&p);
  CHECK_INT(p.count, 3); // parse_args, parse_args_inner, parse
  CHECK_STR(p.items[0].word, "parse_args");       // seen 3 times
  CHECK_STR(p.items[1].word, "parse_args_inner"); // 2 times
  CHECK_STR(p.items[2].word, "parse");            // once

  // Too short, numbers and what is typed itself are no completions.
  wordPickerInit(&p, "a", 16);
  wordIndexOffer(&p);
  CHECK(!has(&p, "ab"));
  CHECK(has(&p, "argc"));
  CHECK(has(&p, "args"));
  wordPickerInit(&p, "123", 16);
  wordIndexOffer(&p);
  CHECK_INT(p.count, 0);
  wordPickerInit(&p, "parse_args", 16);
  wordIndexOffer(&p);
  CHECK(!has(&p, "parse_args")); // itself
  CHECK(has(&p, "parse_args_inner"));

  // A fuzzy match, the first letter kept.
  wordPickerInit(&p, "pai", 16);
  wordIndexOffer(&p);
  CHECK(has(&p, "parse_args_inner"));

  // Non-ASCII words are words.
  wordIndexAddText("la_café(); le café", 20);
  wordPickerInit(&p, "caf", 16);
  wordIndexOffer(&p);
  CHECK(has(&p, "café"));

  // The picker keeps the best `max`.
  wordPickerInit(&p, "pa", 2);
  wordIndexOffer(&p);
  CHECK_INT(p.count, 2);
  CHECK_STR(p.items[0].word, "parse_args");
  wordIndexReset();
}

static void testBuffers(void) {
  Buffer *a = testBufferFromText("int render_frame(void);\nrender_fr\nint render_framebuffer = 0;");
  Buffer *b = testBufferFromText("void render_scene(void) { render_scene(); }");
  WordPicker p;
  CompletionPopup popup;
  a->buffer_id = 1;
  b->buffer_id = 2;
  a->next = b;
  a->prev = b;
  b->next = a;
  b->prev = a;
  E.buffers = a;

  // The cursor is at the end of the second line, in "render_fr": that word
  // is the one being typed.
  a->y = 1;
  a->x = 9;
  wordIndexReset();
  wordPickerInit(&p, "render_fr", 16);
  wordCompletionPick(a, &p);
  CHECK(has(&p, "render_frame"));
  CHECK(has(&p, "render_framebuffer"));
  CHECK_INT(p.count, 2);

  // Other open buffers count too, after the active one.
  wordPickerInit(&p, "render", 16);
  wordCompletionPick(a, &p);
  CHECK_STR(p.items[0].word, "render_frame");
  CHECK(has(&p, "render_scene"));
  CHECK(!has(&p, "render")); // a word of 6 letters typed alone doesn't exist

  // Filling a popup: the server's items stay first, a word the server
  // already offered is not listed twice, the rest are "word" items.
  memset(&popup, 0, sizeof(popup));
  snprintf(popup.items[0].label, sizeof(popup.items[0].label), "render_frame");
  snprintf(popup.items[0].insertText, sizeof(popup.items[0].insertText), "render_frame");
  popup.count = 1;
  E.constantes.WORD_COMPLETION = 1;
  wordCompletionFill(&popup, a, "render_fr");
  CHECK_INT(popup.count, 2);
  CHECK_STR(popup.items[1].label, "render_framebuffer");
  CHECK_STR(popup.items[1].detail, "word");
  CHECK_INT(popup.visible, 1);
  CHECK_INT(popup.selected, 0); // the server's first, ENTER takes it

  // With nothing from a server the popup is passive.
  memset(&popup, 0, sizeof(popup));
  wordCompletionFill(&popup, a, "render_fr");
  CHECK_INT(popup.count, 2);
  CHECK_INT(popup.selected, -1);
  CHECK_INT(popup.visible, 1);

  // One letter asks for too much; nothing is shown, and no server item is
  // dropped.
  memset(&popup, 0, sizeof(popup));
  wordCompletionFill(&popup, a, "r");
  CHECK_INT(popup.count, 0);
  CHECK_INT(popup.visible, 0);

  // Switched off, it adds nothing.
  E.constantes.WORD_COMPLETION = 0;
  memset(&popup, 0, sizeof(popup));
  wordCompletionFill(&popup, a, "render_fr");
  CHECK_INT(popup.count, 0);

  E.buffers = NULL;
  freeBuffer(a);
  freeBuffer(b);
}

static void testWordInTheMiddleIsSkipped(void) {
  // "foo|bar": the cursor is inside a word, whose whole text must not be
  // offered as a completion of its own first half.
  Buffer *a = testBufferFromText("foobar foobaz");
  WordPicker p;
  a->buffer_id = 1;
  a->next = a;
  a->prev = a;
  E.buffers = a;
  a->y = 0;
  a->x = 3;
  wordIndexReset();
  wordPickerInit(&p, "foo", 16);
  wordCompletionPick(a, &p);
  CHECK(!has(&p, "foobar"));
  CHECK(has(&p, "foobaz"));
  E.buffers = NULL;
  freeBuffer(a);
}

int main(void) {
  testInit();
  testIndexAndRanking();
  testBuffers();
  testWordInTheMiddleIsSkipped();
  wordIndexReset();
  return testDone();
}
