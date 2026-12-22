#ifndef NARVAL_WORD_INDEX_H_
#define NARVAL_WORD_INDEX_H_

#include "os/os.h"

#include <stddef.h>

// ─── Words of the project ───────────────────────────────────────────────────
// What word completion offers when there is no language server, when it is
// still indexing, or when it has nothing to say: the identifiers and words
// that already appear in the project. Every file of the project is read
// listed and read once, a few milliseconds per run-loop tick, so a large
// project costs no freeze; the words of the open buffers are read live, at the moment of the
// request, so what was typed a second ago is already offered.

#define WORD_MIN_LEN 3
#define WORD_MAX_LEN 64
// How many candidates a picker keeps.
#define WORD_PICK_MAX 32

typedef struct {
  char word[WORD_MAX_LEN + 1];
  int score;       // lspCompletionMatchScore(): 0 exact-case prefix .. 2 subsequence
  unsigned weight; // higher is offered first
} WordCandidate;

// The best matches for `typed` among the words offered to it (the open
// buffers' via wordPickerOffer(), the project's via wordIndexOffer()).
typedef struct {
  WordCandidate items[WORD_PICK_MAX];
  int count;
  int max;
  const char *typed;
} WordPicker;

void wordPickerInit(WordPicker *p, const char *typed, int max);
// Considers `word` (len bytes, not NUL-terminated) with `weight`. A word
// already picked has the weight added to its own.
void wordPickerOffer(WordPicker *p, const char *word, size_t len, unsigned weight);

// Calls wordPickerOffer() for every word of the index.
void wordIndexOffer(WordPicker *p);

// Adds the words of `text` (len bytes) to the index. Used by the scan, and
// by tests.
void wordIndexAddText(const char *text, size_t len);
// How many different words the index holds.
size_t wordIndexCount(void);
// Is the project scan over (or was there nothing to scan)?
int wordIndexReady(void);

// Is there scan work left for the next ticks? The run loop waits less then.
int wordIndexBusy(void);
// The stream the scan is waiting for (git listing the files), for the run
// loop to wait on; returns how many (0 or 1).
int wordIndexStreams(OsStream **streams, int max);

// Called every run-loop tick: starts the scan of the current project and
// carries it on for a few milliseconds. The last few projects are kept.
void wordIndexTick(void);
// `path` (absolute) was saved: its new words are added.
void wordIndexFileSaved(const char *path);
// Forgets everything (the end of the program).
void wordIndexReset(void);

// Is `c` something an identifier or word starts / goes on with?
int wordIsStartByte(unsigned char c);
int wordIsPartByte(unsigned char c);

#endif // NARVAL_WORD_INDEX_H_
