/**
 * @file word_index.c
 * @brief The words of the project, for completion without a language server.
 * @details A hash set of the words found in the project's files, with how
 * often each appears. The files are listed once (git when the project is a
 * repository, the project walker otherwise), then read a slice of a few
 * milliseconds per tick of the run loop; the set is capped, so a huge tree
 * ends up with the words it met first rather than with all the memory.
 */

#include "project/word_index.h"

#include "base/define.h"
#include "base/galloc.h"
#include "base/project_files.h"
#include "base/subprocess.h"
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
#define LIST_TIMEOUT_MS 4000
#define LIST_MAX_BYTES (16 * 1024 * 1024)

typedef struct {
  uint32_t off; // of the word in the arena; 0 = empty slot
  uint32_t count;
} Slot;

enum { SCAN_IDLE, SCAN_RUNNING, SCAN_DONE };

static struct {
  Slot *slots;
  size_t cap;
  size_t used;
  char *arena; // NUL-terminated words, back to back; byte 0 is padding
  size_t arena_len;
  size_t arena_cap;

  int state;
  char root[PATH_MAX];
  char *list; // NUL-separated relative paths
  size_t list_len;
  size_t list_pos;
  char *file_buf;
  size_t file_cap;
} g;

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
  const size_t new_cap = g.cap ? g.cap * 2 : 4096;
  Slot *fresh = gcalloc(new_cap, sizeof(Slot));
  size_t i;
  size_t at;
  const char *w;
  if (!fresh)
    return 0;
  for (i = 0; i < g.cap; i++) {
    if (!g.slots[i].off)
      continue;
    w = g.arena + g.slots[i].off;
    at = hashWord(w, strlen(w)) & (new_cap - 1);
    while (fresh[at].off)
      at = (at + 1) & (new_cap - 1);
    fresh[at] = g.slots[i];
  }
  gfree(g.slots);
  g.slots = fresh;
  g.cap = new_cap;
  return 1;
}

static void addWord(const char *w, const size_t len) {
  size_t at;
  char *grown;
  size_t cap;
  if (g.used * 2 >= g.cap && !growSlots())
    return;
  at = hashWord(w, len) & (g.cap - 1);
  while (g.slots[at].off) {
    const char *have = g.arena + g.slots[at].off;
    if (strlen(have) == len && memcmp(have, w, len) == 0) {
      if (g.slots[at].count < UINT32_MAX)
        g.slots[at].count++;
      return;
    }
    at = (at + 1) & (g.cap - 1);
  }
  if (g.used >= INDEX_MAX_WORDS || g.arena_len + len + 1 > INDEX_MAX_ARENA)
    return;
  if (g.arena_len + len + 1 > g.arena_cap) {
    cap = g.arena_cap ? g.arena_cap : 65536;
    while (g.arena_len + len + 1 > cap)
      cap *= 2;
    grown = grealloc(g.arena, cap);
    if (!grown)
      return;
    g.arena = grown;
    g.arena_cap = cap;
    if (g.arena_len == 0) {
      g.arena[0] = '\0'; // offset 0 means "empty slot"
      g.arena_len = 1;
    }
  }
  g.slots[at].off = (uint32_t)g.arena_len;
  g.slots[at].count = 1;
  memcpy(g.arena + g.arena_len, w, len);
  g.arena[g.arena_len + len] = '\0';
  g.arena_len += len + 1;
  g.used++;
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
  return g.used;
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

void wordIndexOffer(WordPicker *p) {
  size_t i;
  const char *w;
  for (i = 0; i < g.cap; i++) {
    if (!g.slots[i].off)
      continue;
    w = g.arena + g.slots[i].off;
    wordPickerOffer(p, w, strlen(w), g.slots[i].count > 999 ? 999 : g.slots[i].count);
  }
}

// ─── Scanning the project ───────────────────────────────────────────────────

void wordIndexReset(void) {
  gfree(g.slots);
  gfree(g.arena);
  gfree(g.list);
  gfree(g.file_buf);
  memset(&g, 0, sizeof(g));
}

int wordIndexReady(void) {
  return g.state == SCAN_DONE;
}

typedef struct {
  char *text;
  size_t len;
  size_t cap;
} PathBlob;

static int blobAdd(const char *rel, void *ctx) {
  PathBlob *b = ctx;
  const size_t n = strlen(rel) + 1;
  char *grown;
  size_t cap;
  if (b->len + n > LIST_MAX_BYTES)
    return 1;
  if (b->len + n > b->cap) {
    cap = b->cap ? b->cap : 4096;
    while (b->len + n > cap)
      cap *= 2;
    grown = grealloc(b->text, cap);
    if (!grown)
      return 1;
    b->text = grown;
    b->cap = cap;
  }
  memcpy(b->text + b->len, rel, n);
  b->len += n;
  return 0;
}

static int walkAdd(const char *rel, const char *full, void *ctx) {
  (void)full;
  return blobAdd(rel, ctx);
}

static int endsWith(const char *s, const char *suffix) {
  const size_t n = strlen(s);
  const size_t m = strlen(suffix);
  return n >= m && strcmp(s + n - m, suffix) == 0;
}

// Files whose words are noise: generated, minified, lock files.
static int skipPath(const char *rel) {
  return endsWith(rel, ".min.js") || endsWith(rel, ".min.css") || endsWith(rel, ".map") ||
         endsWith(rel, ".lock") || endsWith(rel, "-lock.json") || endsWith(rel, ".svg") ||
         endsWith(rel, ".pem") || endsWith(rel, ".ttf") || endsWith(rel, ".woff2");
}

static void listFiles(void) {
  char *argv[] = {"git", "-C", g.root, "ls-files", "--cached", "--others",
                  "--exclude-standard", "-z", NULL};
  PathBlob blob = {NULL, 0, 0};
  size_t len = 0;
  char *out;
  if (projectIsGitRepo(g.root)) {
    out = runArgvCaptureBytes(argv, LIST_TIMEOUT_MS, LIST_MAX_BYTES, &len);
    g.list = out;
    g.list_len = out ? len : 0;
    return;
  }
  projectWalkFiles(g.root, walkAdd, &blob);
  g.list = blob.text;
  g.list_len = blob.len;
}

static void scanOneFile(const char *rel) {
  char path[PATH_MAX];
  FILE *f;
  long size;
  size_t got;
  if (skipPath(rel))
    return;
  snprintf(path, sizeof(path), "%s/%s", g.root, rel);
  f = fopen(path, "rb");
  if (!f)
    return;
  if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0 || size > SCAN_MAX_FILE ||
      fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return;
  }
  if ((size_t)size + 1 > g.file_cap) {
    char *grown = grealloc(g.file_buf, (size_t)size + 1);
    if (!grown) {
      fclose(f);
      return;
    }
    g.file_buf = grown;
    g.file_cap = (size_t)size + 1;
  }
  got = fread(g.file_buf, 1, (size_t)size, f);
  fclose(f);
  if (memchr(g.file_buf, '\0', got < 8192 ? got : 8192))
    return; // binary
  wordIndexAddText(g.file_buf, got);
}

void wordIndexTick(void) {
  const char *root;
  long long deadline;
  if (!E.constantes.WORD_COMPLETION)
    return;
  root = projectCurrentRoot();
  if (!root || !*root || strlen(root) >= sizeof(g.root))
    return;
  if (g.state != SCAN_IDLE && strcmp(root, g.root) != 0)
    wordIndexReset();
  if (g.state == SCAN_IDLE) {
    snprintf(g.root, sizeof(g.root), "%s", root);
    listFiles();
    g.state = g.list_len ? SCAN_RUNNING : SCAN_DONE;
    return;
  }
  if (g.state != SCAN_RUNNING)
    return;
  deadline = os_monotonic_ms() + SCAN_SLICE_MS;
  do {
    if (g.list_pos >= g.list_len)
      break;
    scanOneFile(g.list + g.list_pos);
    g.list_pos += strlen(g.list + g.list_pos) + 1;
  } while (os_monotonic_ms() < deadline);
  if (g.list_pos >= g.list_len) {
    gfree(g.list);
    g.list = NULL;
    gfree(g.file_buf);
    g.file_buf = NULL;
    g.file_cap = 0;
    g.state = SCAN_DONE;
  }
}
