/**
 * @file word_completion.c
 * @brief Completion from the words of the open buffers and of the project.
 */

#include "lsp/word_completion.h"

#include "base/define.h"
#include "buffer/buffer.h"
#include "buffer/syntax_highlighter.h"
#include "core/data.h"
#include "core/output.h"
#include "lsp/lsp_ui.h"
#include "os/os.h"
#include "project/word_index.h"
#include "ui/split_screen.h"

#include <string.h>

extern EditorConfig E;

// Nothing is offered for less than this much typed: one letter matches half
// the vocabulary.
#define WORD_MIN_TYPED 2
// Idle time before the words are looked for: with a language server a bit
// longer, to give its answer the first go; without, as soon as typing rests.
#define WORD_DEBOUNCE_MS 80
#define WORD_AFTER_SERVER_MS 350
// What the open buffers weigh against the project's word counts.
#define WEIGHT_ACTIVE 3000u
#define WEIGHT_OPEN 1000u
// Characters of buffers read for one request, so a pile of huge files can't
// make typing stutter.
#define SCAN_BUDGET_CHARS 6000000L

static int s_pending = 0;
static long long s_deadline = 0;

/**
 * @brief Offers every word of `buf` to `picker`; the word the cursor is in
 * (`cursor_row`/`cursor_col`, -1 for none) is the one being typed: left out.
 * @return the characters read.
 */
static long scanBuffer(const struct buffer_t *buf, WordPicker *picker, const unsigned weight,
                       const int cursor_row, const int cursor_col) {
  char word[WORD_MAX_LEN + 1];
  const Row *row;
  const Utf8Char *c;
  long read = 0;
  int y;
  int x;
  int n;
  int start;
  int ok;
  int k;
  for (y = 0; y < buf->numrows && read < SCAN_BUDGET_CHARS; y++) {
    row = &buf->row[y];
    read += row->size;
    x = 0;
    while (x < row->size) {
      c = &row->characters[x];
      if (c->length == 1 ? !wordIsStartByte(c->character[0]) : !is_word_char(c)) {
        x++;
        continue;
      }
      start = x;
      n = 0;
      ok = 1;
      while (x < row->size) {
        c = &row->characters[x];
        if (c->length == 1 ? !wordIsPartByte(c->character[0]) : !is_word_char(c))
          break;
        if (n + c->length > WORD_MAX_LEN)
          ok = 0;
        else
          for (k = 0; k < c->length; k++)
            word[n++] = (char)c->character[k];
        x++;
      }
      if (!ok || n < WORD_MIN_LEN)
        continue;
      if (y == cursor_row && cursor_col >= start && cursor_col <= x)
        continue;
      wordPickerOffer(picker, word, (size_t)n, weight);
    }
  }
  return read;
}

void wordCompletionPick(const struct buffer_t *active, WordPicker *picker) {
  const struct buffer_t *b;
  long budget = SCAN_BUDGET_CHARS;
  int first_id;
  if (active)
    budget -= scanBuffer(active, picker, WEIGHT_ACTIVE, active->y, active->x);
  if (E.buffers) {
    first_id = E.buffers->buffer_id;
    b = E.buffers;
    do {
      if (b != active && b->type == FILE_BUFF && budget > 0)
        budget -= scanBuffer(b, picker, WEIGHT_OPEN, -1, -1);
      b = b->next;
    } while (b->buffer_id != first_id);
  }
  wordIndexOffer(picker);
}

// The identifier a completion label starts with: "push_back(...)" is
// "push_back".
static void labelWord(const char *label, char *out, const size_t out_size) {
  size_t n = 0;
  while (label[n] && n + 1 < out_size && wordIsPartByte((unsigned char)label[n])) {
    out[n] = label[n];
    n++;
  }
  out[n] = '\0';
}

static int popupHasWord(const CompletionPopup *popup, const char *word) {
  char have[128];
  int i;
  for (i = 0; i < popup->count; i++) {
    labelWord(popup->items[i].label, have, sizeof(have));
    if (strcmp(have, word) == 0 || strcmp(popup->items[i].insertText, word) == 0)
      return 1;
  }
  return 0;
}

void wordCompletionFill(CompletionPopup *popup, const struct buffer_t *buf, const char *typed) {
  WordPicker picker;
  CompletionItem *it;
  const int from_server = popup->count;
  int i;
  s_pending = 0;
  if (!E.constantes.WORD_COMPLETION || !typed || !buf || (int)strlen(typed) < WORD_MIN_TYPED)
    return;
  if (popup->count >= COMPLETION_MAX_ITEMS)
    return;
  wordPickerInit(&picker, typed, COMPLETION_MAX_ITEMS);
  wordCompletionPick(buf, &picker);
  for (i = 0; i < picker.count && popup->count < COMPLETION_MAX_ITEMS; i++) {
    if (popupHasWord(popup, picker.items[i].word))
      continue;
    it = &popup->items[popup->count++];
    memset(it, 0, sizeof(*it));
    snprintf(it->label, sizeof(it->label), "%s", picker.items[i].word);
    snprintf(it->insertText, sizeof(it->insertText), "%s", picker.items[i].word);
    snprintf(it->detail, sizeof(it->detail), "word");
    it->kind = 1; // Text: what a word-based completion is
  }
  if (from_server == 0 && popup->count > 0) {
    popup->words_only = 1;
    popup->selected = -1; // passive until CTRL-n / CTRL-p
  }
  popup->visible = popup->count > 0;
}

// ─── The timer ──────────────────────────────────────────────────────────────

void wordCompletionSchedule(void) {
  struct buffer_t *buf;
  LspClient *lsp;
  if (!E.constantes.WORD_COMPLETION)
    return;
  buf = bufferFindById(splitScreenGetActivePane()->buffer_id);
  if (!buf || buf->type != FILE_BUFF || buf->state == READ_ONLY)
    return;
  lsp = lspClientForBuffer(buf);
  s_pending = 1;
  s_deadline = os_monotonic_ms() +
               (E.constantes.LSP && lsp && lsp->state == LSP_READY ? WORD_AFTER_SERVER_MS
                                                                   : WORD_DEBOUNCE_MS);
}

void wordCompletionCancel(void) {
  s_pending = 0;
}

void wordCompletionTick(void) {
  EditorPane *active;
  struct buffer_t *buf;
  char typed[128];
  if (!s_pending || os_monotonic_ms() < s_deadline)
    return;
  s_pending = 0;
  if (!E.constantes.WORD_COMPLETION || E.lsp_completion.visible)
    return;
  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf || buf->type != FILE_BUFF)
    return;
  lspTypedWord(typed, sizeof(typed));

  memset(&E.lsp_completion, 0, sizeof(E.lsp_completion));
  E.lsp_completion.origin_x = active->cursor_x + active->origin_x + editorGutterWidth(buf) + 1;
  E.lsp_completion.origin_y = active->cursor_y + active->origin_y + 2;
  snprintf(E.lsp_completion.typed, sizeof(E.lsp_completion.typed), "%s", typed);
  wordCompletionFill(&E.lsp_completion, buf, typed);
}
