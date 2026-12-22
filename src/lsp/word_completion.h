#ifndef NARVAL_WORD_COMPLETION_H_
#define NARVAL_WORD_COMPLETION_H_

#include "lsp/lsp_types.h"
#include "buffer/buffer_types.h"
#include "project/word_index.h"

// ─── Completion from the words of the project ───────────────────────────────
// What completes a word when the language server can't: none for the file,
// not started yet, still indexing, slow, or it just has nothing. The words
// come from the open buffers and from the project's files (project/
// word_index.c). With a server, its items come first and the words fill what
// is left of the popup; without one, the words are all there is, and the
// popup waits to be asked (CTRL-n / CTRL-p) rather than taking ENTER, so
// typing prose never turns a newline into a completion.

// Called when a word character was typed: (re)starts the idle timer.
void wordCompletionSchedule(void);
// Called for any other key: drops the pending request.
void wordCompletionCancel(void);
// Called every run-loop tick: shows the words once the timer is out.
void wordCompletionTick(void);

// Fills the free rows of `popup` with the words matching `typed` that its
// items don't have already, and shows it when it ends up with any. With no
// item from the server the popup is passive (selected = -1).
void wordCompletionFill(CompletionPopup *popup, const struct buffer_t *buf, const char *typed);

// Collects the best words for `typed` into `picker`: the active buffer's
// first (a word being typed right here doesn't count), then the other open
// files', then the project's.
void wordCompletionPick(const struct buffer_t *active, WordPicker *picker);

#endif // NARVAL_WORD_COMPLETION_H_
