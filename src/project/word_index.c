/**
 * @file word_index.c
 * @brief The words of the project, for completion without a language server.
 * @details A hash set of the words found in the project's files, with how
 * often each appears. The files are listed once (git ls-files in the
 * background when the project is a repository, the project walker
 * otherwise), then read; both take a slice of a few milliseconds per tick
 * of the run loop, so the editor never waits for them; the set is capped, so a huge tree
 * ends up with the words it met first rather than with all the memory.
 */

#include "project/word_index.h"

#include "base/debug_log.h"
#include "base/define.h"
#include "base/galloc.h"
#include "base/project_files.h"
#include "core/data.h"
#include "lsp/lsp_ui.h"
#include "os/os.h"
#include "project/project.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern EditorConfig E;

#define INDEX_MAX_WORDS 400000
#define INDEX_MAX_ARENA (24u * 1024 * 1024)
#define SCAN_MAX_FILE (1024L * 1024)     // bigger files are generated or data
#define SCAN_SLICE_MS 8                  // spent on the scan per tick
#define LIST_MAX_BYTES (16 * 1024 * 1024)

typedef struct {
  uint32_t off; // of the word in the arena; 0 = empty slot
  uint32_t count;
} Slot;

enum { SCAN_IDLE, SCAN_LISTING_GIT, SCAN_LISTING_WALK, SCAN_READING, SCAN_DONE };

typedef struct {
  Slot *slots;
  size_t cap;
  size_t used;
  char *arena; // NUL-terminated words, back to back; byte 0 is padding
  size_t arena_len;
  size_t arena_cap;

  int state;
  unsigned last_used; // which index to drop for a new project
  char root[PATH_MAX];
  OsProc *git;       // listing: git ls-files ...
  ProjectWalk *walk; // ... or, outside a repository, the project walker
  char *list;        // NUL-separated relative paths
  size_t list_len;
  size_t list_cap;
  size_t list_pos;
} WordIndex;

// One per project, the last few used: going back and forth between two
// projects' buffers (or daemon windows) must not read them again each time.
#define MAX_INDEXES 4
static WordIndex s_indexes[MAX_INDEXES];
static WordIndex *g = &s_indexes[0]; // the current project's
static unsigned s_clock = 0;
static char *s_file_buf = NULL; // the file being read
static size_t s_file_cap = 0;

int wordIsStartByte(const unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}

int wordIsPartByte(const unsigned char c) {
  return wordIsStartByte(c) || (c >= '0' && c <= '9');
}

// ─── The hash set ───────────────────────────────────────────────────────────

static uint32_t hashWord(const char *w, const size_t len) {
  uint32_t h = 2166136261u;
  size_t i;
  for (i = 0; i < len; i++)
    h = (h ^ (unsigned char)w[i]) * 16777619u;
  return h;
}

static int growSlots(void) {
  const size_t new_cap = g->cap ? g->cap * 2 : 4096;
  Slot *fresh = gcalloc(new_cap, sizeof(Slot));
  size_t i;
  size_t at;
  const char *w;
  if (!fresh)
    return 0;
  for (i = 0; i < g->cap; i++) {
    if (!g->slots[i].off)
      continue;
    w = g->arena + g->slots[i].off;
    at = hashWord(w, strlen(w)) & (new_cap - 1);
    while (fresh[at].off)
      at = (at + 1) & (new_cap - 1);
    fresh[at] = g->slots[i];
  }
  gfree(g->slots);
  g->slots = fresh;
  g->cap = new_cap;
  return 1;
}

static void addWord(const char *w, const size_t len) {
  size_t at;
  char *grown;
  size_t cap;
  if (g->used * 2 >= g->cap && !growSlots())
    return;
  at = hashWord(w, len) & (g->cap - 1);
  while (g->slots[at].off) {
    const char *have = g->arena + g->slots[at].off;
    if (strlen(have) == len && memcmp(have, w, len) == 0) {
      if (g->slots[at].count < UINT32_MAX)
        g->slots[at].count++;
      return;
    }
    at = (at + 1) & (g->cap - 1);
  }
  if (g->used >= INDEX_MAX_WORDS || g->arena_len + len + 1 > INDEX_MAX_ARENA)
    return;
  if (g->arena_len + len + 1 > g->arena_cap) {
    cap = g->arena_cap ? g->arena_cap : 65536;
    while (g->arena_len + len + 1 > cap)
      cap *= 2;
    grown = grealloc(g->arena, cap);
    if (!grown)
      return;
    g->arena = grown;
    g->arena_cap = cap;
    if (g->arena_len == 0) {
      g->arena[0] = '\0'; // offset 0 means "empty slot"
      g->arena_len = 1;
    }
  }
  g->slots[at].off = (uint32_t)g->arena_len;
  g->slots[at].count = 1;
  memcpy(g->arena + g->arena_len, w, len);
  g->arena[g->arena_len + len] = '\0';
  g->arena_len += len + 1;
  g->used++;
}

void wordIndexAddText(const char *text, const size_t len) {
  size_t i = 0;
  size_t start;
  while (i < len) {
    if (!wordIsStartByte((unsigned char)text[i])) {
      i++;
      continue;
    }
    start = i;
    while (i < len && wordIsPartByte((unsigned char)text[i]))
      i++;
    if (i - start >= WORD_MIN_LEN && i - start <= WORD_MAX_LEN)
      addWord(text + start, i - start);
  }
}

size_t wordIndexCount(void) {
  return g->used;
}

// ─── Picking the best matches ───────────────────────────────────────────────

void wordPickerInit(WordPicker *p, const char *typed, const int max) {
  p->count = 0;
  p->max = max > WORD_PICK_MAX ? WORD_PICK_MAX : max;
  p->typed = typed ? typed : "";
}

// Is a better than b?
static int candidateBetter(const WordCandidate *a, const WordCandidate *b) {
  if (a->score != b->score)
    return a->score < b->score;
  if (a->weight != b->weight)
    return a->weight > b->weight;
  if (strlen(a->word) != strlen(b->word))
    return strlen(a->word) < strlen(b->word);
  return strcmp(a->word, b->word) < 0;
}

void wordPickerOffer(WordPicker *p, const char *word, const size_t len, const unsigned weight) {
  WordCandidate cand;
  int score;
  int i;
  if (len < WORD_MIN_LEN || len > WORD_MAX_LEN || p->max <= 0)
    return;
  memcpy(cand.word, word, len);
  cand.word[len] = '\0';
  if (strcmp(cand.word, p->typed) == 0)
    return; // what is already typed completes to nothing
  score = lspCompletionMatchScore(cand.word, p->typed);
  if (score < 0)
    return;
  cand.score = score;
  cand.weight = weight;

  for (i = 0; i < p->count; i++)
    if (strcmp(p->items[i].word, cand.word) == 0) {
      p->items[i].weight += weight;
      // Moved up to where its new weight puts it.
      while (i > 0 && candidateBetter(&p->items[i], &p->items[i - 1])) {
        WordCandidate t = p->items[i];
        p->items[i] = p->items[i - 1];
        p->items[i - 1] = t;
        i--;
      }
      return;
    }

  if (p->count == p->max && !candidateBetter(&cand, &p->items[p->count - 1]))
    return;
  i = p->count < p->max ? p->count++ : p->count - 1;
  p->items[i] = cand;
  while (i > 0 && candidateBetter(&p->items[i], &p->items[i - 1])) {
    WordCandidate t = p->items[i];
    p->items[i] = p->items[i - 1];
    p->items[i - 1] = t;
    i--;
  }
}

static int asciiFold(const int c) {
  return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

void wordIndexOffer(WordPicker *p) {
  const char *w;
  const int first = asciiFold((unsigned char)p->typed[0]);
  size_t i;
  for (i = 0; i < g->cap; i++) {
    if (!g->slots[i].off)
      continue;
    w = g->arena + g->slots[i].off;
    // Every kind of match starts with the first letter typed.
    if (first && asciiFold((unsigned char)w[0]) != first)
      continue;
    wordPickerOffer(p, w, strlen(w), g->slots[i].count > 999 ? 999 : g->slots[i].count);
  }
}

// ─── Scanning the project ───────────────────────────────────────────────────

static void indexFree(WordIndex *ix) {
  if (ix->git)
    os_proc_free(ix->git); // kills it if it is still running
  projectWalkClose(ix->walk);
  gfree(ix->slots);
  gfree(ix->arena);
  gfree(ix->list);
  memset(ix, 0, sizeof(*ix));
}

void wordIndexReset(void) {
  int i;
  for (i = 0; i < MAX_INDEXES; i++)
    indexFree(&s_indexes[i]);
  g = &s_indexes[0];
  gfree(s_file_buf);
  s_file_buf = NULL;
  s_file_cap = 0;
}

int wordIndexReady(void) {
  return g->state == SCAN_DONE;
}

int wordIndexBusy(void) {
  return E.constantes.WORD_COMPLETION && g->state != SCAN_IDLE && g->state != SCAN_DONE;
}

int wordIndexStreams(OsStream **streams, const int max) {
  if (g->state != SCAN_LISTING_GIT || max < 1)
    return 0;
  streams[0] = os_proc_output(g->git);
  return 1;
}

/** @brief Appends `n` bytes of the file list; 0 once it is full. */
static int listAppend(const char *data, const size_t n) {
  char *grown;
  size_t cap;
  if (g->list_len + n + 1 > LIST_MAX_BYTES)
    return 0;
  if (g->list_len + n + 1 > g->list_cap) {
    cap = g->list_cap ? g->list_cap : 16384;
    while (g->list_len + n + 1 > cap)
      cap *= 2;
    grown = grealloc(g->list, cap);
    if (!grown)
      return 0;
    g->list = grown;
    g->list_cap = cap;
  }
  memcpy(g->list + g->list_len, data, n);
  g->list_len += n;
  g->list[g->list_len] = '\0'; // a name cut short is still a string
  return 1;
}

static int endsWith(const char *s, const char *suffix) {
  const size_t n = strlen(s);
  const size_t m = strlen(suffix);
  return n >= m && strcmp(s + n - m, suffix) == 0;
}

// Files whose words are noise: generated, minified, lock files.
static int skipPath(const char *rel) {
  static const char *const skipped[] = {".min.js", ".min.css", ".map", ".lock", "-lock.json",
                                        ".svg",    ".pem",     NULL};
  int i;
  for (i = 0; skipped[i]; i++)
    if (endsWith(rel, skipped[i]))
      return 1;
  return 0;
}

static void startListing(void) {
  // Not the repository's core.fsmonitor program: this starts by itself.
  const char *argv[] = {"git",      "-C",       g->root,    "-c",
                        "core.fsmonitor=false", "ls-files", "--cached",
                        "--others", "--exclude-standard",   "-z", NULL};
  OsSpawn spawn;
  memset(&spawn, 0, sizeof(spawn));
  spawn.argv = argv;
  spawn.stderr_mode = OS_STDERR_DISCARD;
  spawn.no_prompt = 1;
  g->git = os_proc_spawn(&spawn);
  g->state = SCAN_LISTING_GIT;
  if (!g->git) {
    g->walk = projectWalkOpen(g->root);
    g->state = g->walk ? SCAN_LISTING_WALK : SCAN_DONE;
  }
}

static void startReading(void) {
  g->list_pos = 0;
  g->state = SCAN_READING;
}

/** @brief Takes what git has written so far, for at most this tick's slice. */
static void listFromGit(const long long deadline) {
  char chunk[16384];
  long n;
  int code = -1;
  do {
    n = os_stream_read(os_proc_output(g->git), chunk, sizeof(chunk), 0);
    if (n == 0)
      return;
    if (n > 0 && listAppend(chunk, (size_t)n))
      continue;
    // The end of the list (or as much of it as is kept).
    if (n > 0)
      os_proc_kill(g->git);
    os_proc_wait(g->git, 1000, &code);
    os_proc_free(g->git);
    g->git = NULL;
    if (n < 0 && code != 0 && g->list_len == 0) {
      // Not a repository, or no git: the walker lists the files.
      g->walk = projectWalkOpen(g->root);
      g->state = g->walk ? SCAN_LISTING_WALK : SCAN_DONE;
    } else
      startReading();
    return;
  } while (os_monotonic_ms() < deadline);
}

static void listFromWalk(const long long deadline) {
  char rel[OS_PATH_MAX];
  int found;
  do {
    found = projectWalkNext(g->walk, rel, sizeof(rel));
    if (found < 0 || (found == 1 && !listAppend(rel, strlen(rel) + 1))) {
      projectWalkClose(g->walk);
      g->walk = NULL;
      startReading();
      return;
    }
  } while (os_monotonic_ms() < deadline);
}

static void readFile(const char *root, const char *rel) {
  char path[PATH_MAX];
  OsFileInfo info;
  FILE *f;
  char *grown;
  size_t got;
  if (skipPath(rel))
    return;
  snprintf(path, sizeof(path), "%s/%s", root, rel);
  // Not a named pipe (its size is 0: opening one would wait for its writer)
  // nor a link, whose target is read under its own name.
  if (os_file_info(path, &info) != 0 || info.is_dir || info.is_link || info.size <= 0 ||
      info.size > SCAN_MAX_FILE)
    return;
  if ((size_t)info.size > s_file_cap) {
    grown = grealloc(s_file_buf, (size_t)info.size);
    if (!grown)
      return;
    s_file_buf = grown;
    s_file_cap = (size_t)info.size;
  }
  f = fopen(path, "rb");
  if (!f)
    return;
  got = fread(s_file_buf, 1, (size_t)info.size, f);
  fclose(f);
  if (memchr(s_file_buf, '\0', got < 8192 ? got : 8192))
    return; // binary
  wordIndexAddText(s_file_buf, got);
}

void wordIndexFileSaved(const char *path) {
  WordIndex *const current = g;
  size_t n;
  int i;
  for (i = 0; i < MAX_INDEXES; i++) {
    g = &s_indexes[i];
    n = strlen(g->root);
    // A project still being listed or read gets to the file by itself.
    if (g->state == SCAN_DONE && n > 0 && strncmp(path, g->root, n) == 0 &&
        (path[n] == '/' || path[n] == '\\'))
      readFile(g->root, path + n + 1);
  }
  g = current;
}

/** @brief Makes `root`'s index the current one, taking the slot of the project left longest ago for a new one. */
static void selectIndex(const char *root) {
  int i;
  if (strcmp(g->root, root) != 0) {
    WordIndex *oldest = &s_indexes[0];
    for (i = 0; i < MAX_INDEXES; i++) {
      if (strcmp(s_indexes[i].root, root) == 0)
        break;
      if (s_indexes[i].last_used < oldest->last_used)
        oldest = &s_indexes[i];
    }
    if (i < MAX_INDEXES)
      g = &s_indexes[i];
    else {
      g = oldest;
      indexFree(g);
      snprintf(g->root, sizeof(g->root), "%s", root);
    }
    g->last_used = ++s_clock;
  }
}

void wordIndexTick(void) {
  const char *root;
  const long long deadline = os_monotonic_ms() + SCAN_SLICE_MS;
  if (!E.constantes.WORD_COMPLETION)
    return;
  root = projectCurrentRoot();
  if (!root || !*root || strlen(root) >= sizeof(g->root))
    return;
  selectIndex(root);
  switch (g->state) {
  case SCAN_IDLE:
    startListing();
    break;
  case SCAN_LISTING_GIT:
    listFromGit(deadline);
    break;
  case SCAN_LISTING_WALK:
    listFromWalk(deadline);
    break;
  case SCAN_READING:
    while (g->list_pos < g->list_len) {
      readFile(g->root, g->list + g->list_pos);
      g->list_pos += strlen(g->list + g->list_pos) + 1;
      if (os_monotonic_ms() >= deadline)
        return;
    }
    gfree(g->list);
    g->list = NULL;
    g->list_len = g->list_cap = 0;
    g->state = SCAN_DONE;
    logInfo("[words] %s: %zu words", g->root, g->used);
    break;
  default:
    break;
  }
}
