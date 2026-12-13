/**
 * @file json_arena.c
 * @brief cJSON's allocator: galloc, or an arena for language server messages
 * (see json_arena.h).
 */

#include "base/json_arena.h"
#include "base/cJSON.h"
#include "base/galloc.h"

#include <stdint.h>

// The arena is a list of chunks, each galloc'd (so the memory inspector sees
// it), allocated from the front, and all given back once the message has been
// handled: nothing stays between messages.
typedef struct jsonChunk {
  struct jsonChunk *next;
  size_t size;
  size_t used;
  // The memory follows, aligned like `align`.
  union { long double ld; void *p; long long ll; } align[1];
} JsonChunk;

#define JSON_FIRST_CHUNK (64 * 1024)
#define JSON_MAX_CHUNK (8 * 1024 * 1024)
#define JSON_ALIGN sizeof(((JsonChunk *)0)->align[0])

static JsonChunk *g_chunks = NULL; // newest first
static int g_depth = 0;            // jsonArenaBegin()s not yet ended

static void *jsonGalloc(size_t size) { return galloc(size); }

static unsigned char *chunkMemory(JsonChunk *c) { return (unsigned char *)c->align; }

static JsonChunk *chunkNew(const size_t size) {
  JsonChunk *c = galloc(sizeof(JsonChunk) + size);
  if (!c)
    return NULL;
  c->next = g_chunks;
  c->size = size;
  c->used = 0;
  g_chunks = c;
  return c;
}

static void *jsonArenaAlloc(size_t size) {
  JsonChunk *c = g_chunks;
  size_t want;
  void *p;
  size = (size + JSON_ALIGN - 1) / JSON_ALIGN * JSON_ALIGN;
  if (!c || c->size - c->used < size) {
    // Each chunk twice the last, up to JSON_MAX_CHUNK; anything too big
    // for one is galloc'd on its own (and freed by jsonFree() like any).
    want = c ? c->size * 2 : JSON_FIRST_CHUNK;
    if (want > JSON_MAX_CHUNK)
      want = JSON_MAX_CHUNK;
    if (size > want / 4)
      return galloc(size);
    c = chunkNew(want);
    if (!c)
      return galloc(size);
  }
  p = chunkMemory(c) + c->used;
  c->used += size;
  return p;
}

int jsonArenaOwns(const void *p) {
  const JsonChunk *c;
  const unsigned char *q = p;
  for (c = g_chunks; c; c = c->next)
    if ((uintptr_t)q >= (uintptr_t)c->align && (uintptr_t)q < (uintptr_t)c->align + c->size)
      return 1;
  return 0;
}

void jsonFree(void *p) {
  if (!p || jsonArenaOwns(p))
    return;
  gfree(p);
}

static void setHooks(void *(*alloc)(size_t)) {
  cJSON_Hooks hooks;
  hooks.malloc_fn = alloc;
  hooks.free_fn = jsonFree;
  cJSON_InitHooks(&hooks);
}

void jsonHooksInstall(void) { setHooks(jsonGalloc); }

void jsonArenaBegin(void) {
  g_depth++;
  setHooks(jsonArenaAlloc);
}

void jsonArenaPause(void) { setHooks(jsonGalloc); }

void jsonArenaEnd(void) {
  JsonChunk *next;
  if (g_depth > 0)
    g_depth--;
  if (g_depth > 0)
    return;
  while (g_chunks) {
    next = g_chunks->next;
    gfree(g_chunks);
    g_chunks = next;
  }
}
