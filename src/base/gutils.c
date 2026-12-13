#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/galloc.h"
#include "os/os.h"

static struct dataBlock_t * blocks = NULL;
static int blockAmount = 0;
static unsigned long long g_seq = 0; // the last block's dataBlock_t.seq

// ─── Lock ───────────────────────────────────────────────────────────────────
// narval itself allocates from one thread, but narval-gui hands SDL's
// allocator to galloc (gui_sdl.c), and SDL can allocate from threads of its
// own. Every public entry point below takes this lock; the static helpers
// assume it is held. Uncontended, it costs a few nanoseconds per call.
void gLock(void) { os_alloc_lock(); }
void gUnlock(void) { os_alloc_unlock(); }

// ─── Address index ──────────────────────────────────────────────────────────
// The list above is kept for ordered inspection (gBlocks(), the memory
// inspector), but finding a block by address through it meant walking from
// the newest block back: a row allocated early in a 50k-line file sits ~50k
// nodes deep, so every keystroke on it paid that walk, and opening the file
// paid it once per row. This chained hash table makes grealloc/gfree O(1).
// It's allocated with the raw allocator — tracking the tracker makes no sense.

static struct dataBlock_t ** g_index = NULL;
static size_t g_index_size = 0; // a power of two, or 0 if never allocated

static size_t indexSlot(const void * address, const size_t size) {
  uint64_t x = (uint64_t) (uintptr_t) address;
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  return (size_t) x & (size - 1);
}

// Rebuilds the index at twice the size, from the list itself — which also
// picks up any block inserted while a previous grow had failed.
static void indexGrow(void) {
  const size_t new_size = g_index_size ? g_index_size * 2 : 1024;
  struct dataBlock_t ** table = calloc(new_size, sizeof(*table));
  struct dataBlock_t * p;
  size_t slot;
  if (!table)
    return; // keep the old index (or none: findBlock falls back to the list)
  for (p = blocks; p; p = p->lastBlock) {
    slot = indexSlot(p->address, new_size);
    p->hashNext = table[slot];
    table[slot] = p;
  }
  free(g_index); // raw, like `table`; gfree() would take the held lock
  g_index = table;
  g_index_size = new_size;
}

static void indexInsert(struct dataBlock_t * block) {
  size_t slot;
  if ((size_t) blockAmount > g_index_size) {
    indexGrow(); // rehashes every listed block, `block` included
    if (g_index && (size_t) blockAmount <= g_index_size)
      return;
  }
  if (!g_index)
    return;
  slot = indexSlot(block->address, g_index_size);
  block->hashNext = g_index[slot];
  g_index[slot] = block;
}

static void indexRemove(const struct dataBlock_t * block) {
  struct dataBlock_t ** link;
  if (!g_index)
    return;
  link = &g_index[indexSlot(block->address, g_index_size)];
  while (*link) {
    if (*link == block) {
      *link = block->hashNext;
      return;
    }
    link = &(*link)->hashNext;
  }
}

static struct dataBlock_t * findBlock(const void * address) {
  struct dataBlock_t * p;
  if (g_index) {
    p = g_index[indexSlot(address, g_index_size)];
    for (; p; p = p->hashNext)
      if (p->address == address)
        return p;
    return NULL;
  }
  for (p = blocks; p; p = p->lastBlock)
    if (p->address == address)
      return p;
  return NULL;
}

// The records themselves come from slabs, kept on a free list (linked
// through hashNext): a malloc and a free of a record for every galloc and
// gfree doubled what an allocation cost, and an LSP reply makes tens of
// thousands of them. The slabs go back once nothing is tracked, like the
// index. Lock held, for both.
#define RECORDS_PER_SLAB 256

struct recordSlab {
  struct recordSlab * next;
  struct dataBlock_t records[RECORDS_PER_SLAB];
};

static struct recordSlab * g_slabs = NULL;
static struct dataBlock_t * g_free_records = NULL;
static size_t g_slab_count = 0;

static struct dataBlock_t * recordNew(void) {
  struct recordSlab * slab;
  struct dataBlock_t * record;
  int i;
  if (!g_free_records) {
    slab = malloc(sizeof(*slab));
    if (!slab)
      return NULL;
    slab->next = g_slabs;
    g_slabs = slab;
    g_slab_count++;
    for (i = RECORDS_PER_SLAB - 1; i >= 0; i--) {
      slab->records[i].hashNext = g_free_records;
      g_free_records = &slab->records[i];
    }
  }
  record = g_free_records;
  g_free_records = record->hashNext;
  return record;
}

static void recordFree(struct dataBlock_t * record) {
  record->hashNext = g_free_records;
  g_free_records = record;
}

static void recordSlabsRelease(void) {
  struct recordSlab * next;
  while (g_slabs) {
    next = g_slabs->next;
    free(g_slabs);
    g_slabs = next;
  }
  g_free_records = NULL;
  g_slab_count = 0;
}

// Links a freshly allocated `data` into the list and the index.
static void * track(void * data, const size_t size, const char * file, const int line, const char * func) {
  struct dataBlock_t * new_block = data ? recordNew() : NULL;
  if (!new_block) { // Allocation failed
    free(data);
    return NULL;
  }

  blockAmount++;
  new_block->address = data;
  new_block->size = size;
  new_block->lastBlock = NULL;
  new_block->nextBlock = NULL;
  new_block->hashNext = NULL;
  new_block->file = file;
  new_block->line = line;
  new_block->func = func;
  new_block->seq = ++g_seq;

  if (!blocks) // First allocation
    blocks = new_block;
  else {
    new_block->lastBlock = blocks;
    blocks->nextBlock = new_block;
    blocks = new_block;
  }
  indexInsert(new_block);

  return data;
}

void * galloc_impl(const size_t size, const char * file, const int line, const char * func){
  void * data = malloc(size);
  gLock();
  data = track(data, size, file, line, func);
  gUnlock();
  return data;
}

void * gcalloc_impl(const size_t num, const size_t size, const char * file, const int line, const char * func){
  void * data = calloc(num, size);
  gLock();
  data = track(data, num * size, file, line, func);
  gUnlock();
  return data;
}

char * gstrdup_impl(const char * s, const char * file, const int line, const char * func){
  const size_t size = strlen(s) + 1;
  char * copy = galloc_impl(size, file, line, func);
  if (copy)
    memcpy(copy, s, size);
  return copy;
}

void * grealloc_impl(void * address, const size_t size, const char * file, const int line, const char * func){
  struct dataBlock_t * data_block;
  void * new_data;
  // realloc(NULL, size) == malloc(size); track it like any other
  // allocation. Calls galloc_impl directly (not the galloc() macro) so the
  // block is attributed to the original caller's site, not this line.
  if (!address)
    return galloc_impl(size, file, line, func);

  gLock();
  data_block = findBlock(address);
  // Not one of ours (calloc/strdup/asprintf/getline/...) -> defer to the
  // real allocator so the existing data is preserved; it stays untracked
  // afterwards, same as before this call.
  if (!data_block) {
    gUnlock();
    return realloc(address, size);
  }

  new_data = realloc(data_block->address, size);
  if (!new_data) {
    gUnlock();
    return NULL;
  }
  if (new_data != data_block->address) {
    indexRemove(data_block); // keyed by the old address
    data_block->address = new_data;
    indexInsert(data_block);
  }
  data_block->size = size;
  data_block->file = file;
  data_block->line = line;
  data_block->func = func;
  gUnlock();

  return new_data;
}

// Takes `pBlock` off the list and the index and frees it (not the memory
// it lists). Lock held.
static void untrack(struct dataBlock_t * pBlock) {
  indexRemove(pBlock);
  blockAmount--;
  // If is the last allocated block
  if (!(pBlock->nextBlock)){
    blocks = pBlock->lastBlock;
    if (blocks)
      pBlock->lastBlock->nextBlock = NULL;
  } else {
    if (pBlock->lastBlock) // not the first allocated
      pBlock->lastBlock->nextBlock = pBlock->nextBlock;
    pBlock->nextBlock->lastBlock = pBlock->lastBlock;
  }
  recordFree(pBlock);
  if (blockAmount == 0) {
    // Nothing left to find: give the index and the records back too, so a
    // clean exit leaves nothing allocated at all. The next galloc()
    // rebuilds them.
    free(g_index);
    g_index = NULL;
    g_index_size = 0;
    recordSlabsRelease();
  }
}

void gfree(void * data){
  struct dataBlock_t * pBlock;
  if (!data)
    return;
  gLock();
  pBlock = findBlock(data);
  if (!pBlock) {
    // Not one of ours (calloc/strdup/asprintf/getline/...) -> defer to
    // the real free() so nothing leaks just because it wasn't galloc'd.
    gUnlock();
    free(data);
    return;
  }
  free(pBlock->address);
  untrack(pBlock);
  gUnlock();
}

void * gadopt_impl(void * data, const size_t size, const char * file, const int line, const char * func){
  struct dataBlock_t * new_block;
  if (!data)
    return NULL;
  gLock();
  new_block = recordNew();
  if (new_block) {
    blockAmount++;
    new_block->address = data;
    new_block->size = size;
    new_block->lastBlock = blocks;
    new_block->nextBlock = NULL;
    new_block->hashNext = NULL;
    new_block->file = file;
    new_block->line = line;
    new_block->func = func;
    new_block->seq = ++g_seq;
    if (blocks)
      blocks->nextBlock = new_block;
    blocks = new_block;
    indexInsert(new_block);
  }
  gUnlock();
  return data;
}

void gforget(void * data){
  struct dataBlock_t * pBlock;
  if (!data)
    return;
  gLock();
  pBlock = findBlock(data);
  if (pBlock)
    untrack(pBlock);
  gUnlock();
}

// What tracking itself costs, outside every block's own size: the record
// slabs (a dataBlock_t per block, and the free ones) plus the address
// index. Lock held.
static size_t trackerOverhead(void) {
  return g_slab_count * sizeof(struct recordSlab) +
         g_index_size * sizeof(*g_index);
}

// One allocation site in gReportMemory()'s summary.
struct allocSite {
  const char * file;
  int line;
  const char * func;
  size_t count;
  size_t bytes;
};

static int sameSite(const struct allocSite * s, const struct dataBlock_t * b) {
  return s->line == b->line && strcmp(s->file, b->file) == 0 &&
         strcmp(s->func, b->func) == 0;
}

static int bySizeDescending(const void * a, const void * b) {
  const struct allocSite * x = a;
  const struct allocSite * y = b;
  if (x->bytes != y->bytes)
    return x->bytes < y->bytes ? 1 : -1;
  if (x->count != y->count)
    return x->count < y->count ? 1 : -1;
  return 0;
}

int gReportMemory(FILE * out) {
  // Raw allocator throughout: reporting must not add tracked blocks.
  struct allocSite * sites = NULL;
  size_t nsites = 0;
  size_t cap = 0;
  size_t total = 0;
  size_t i;
  const struct dataBlock_t * p;
  struct allocSite * grown;
  int amount;
  size_t overhead;

  gLock();
  for (p = blocks; p; p = p->lastBlock) {
    total += p->size;
    for (i = 0; i < nsites && !sameSite(&sites[i], p); i++)
      ;
    if (i == nsites) {
      if (nsites == cap) {
        cap = cap ? cap * 2 : 64;
        grown = realloc(sites, cap * sizeof(*sites));
        if (!grown)
          break;
        sites = grown;
      }
      sites[nsites].file = p->file;
      sites[nsites].line = p->line;
      sites[nsites].func = p->func;
      sites[nsites].count = 0;
      sites[nsites].bytes = 0;
      nsites++;
    }
    sites[i].count++;
    sites[i].bytes += p->size;
  }
  amount = blockAmount;
  overhead = trackerOverhead();
  gUnlock();
  if (sites)
    qsort(sites, nsites, sizeof(*sites), bySizeDescending);

  fprintf(out, "%8s %12s  %s\n", "blocks", "bytes", "allocated at");
  for (i = 0; i < nsites; i++)
    fprintf(out, "%8lu %12lu  %s:%d (%s)\n", (unsigned long) sites[i].count,
            (unsigned long) sites[i].bytes, sites[i].file, sites[i].line,
            sites[i].func);
  fprintf(out, "%8d %12lu  total, from %lu allocation sites\n", amount,
          (unsigned long) total, (unsigned long) nsites);
  fprintf(out, "%8s %12lu  galloc's own bookkeeping (not in the total)\n", "",
          (unsigned long) overhead);
  free(sites);
  return amount;
}

struct dataBlock_t * gBlocks(void) {
  return blocks;
}

int gBlockCount(void) {
  int amount;
  gLock();
  amount = blockAmount;
  gUnlock();
  return amount;
}

int gSnapshot(struct dataBlock_t * out, const int max) {
  const struct dataBlock_t * p;
  int n = 0;
  gLock();
  for (p = blocks; p && n < max; p = p->lastBlock)
    out[n++] = *p;
  gUnlock();
  return n;
}

unsigned long long gSequence(void) {
  unsigned long long seq;
  gLock();
  seq = g_seq;
  gUnlock();
  return seq;
}

size_t gTrackerOverhead(void) {
  size_t overhead;
  gLock();
  overhead = trackerOverhead();
  gUnlock();
  return overhead;
}
