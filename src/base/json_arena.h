#ifndef NARVAL_JSON_ARENA_H_
#define NARVAL_JSON_ARENA_H_

/**
 * @file json_arena.h
 * @brief cJSON's allocator: galloc, or an arena for the messages a language
 * server sends.
 * @details A clangd reply for a big file is megabytes of JSON: hundreds of
 * thousands of nodes, each a galloc (a lock and a hash insert) and a gfree.
 * Parsed into the arena instead, the nodes cost a pointer bump, and freeing
 * them nothing; the arena is emptied once the message has been handled.
 *
 *   jsonHooksInstall();          // once: cJSON allocates through galloc
 *   jsonArenaBegin();            // the parse below allocates in the arena
 *   root = cJSON_Parse(json);
 *   jsonArenaPause();            // what handlers add is galloc'd again
 *   ... handle root ...
 *   cJSON_Delete(root);          // frees the galloc'd parts only
 *   jsonArenaEnd();              // the arena is emptied
 *
 * Begin/End nest (a handler that waits for another reply handles it inside
 * its own); the arena is emptied when the outermost one ends. A node of an
 * arena tree must not outlive its jsonArenaEnd(): keep a cJSON_Duplicate()
 * or a copy of the text instead.
 */

#include <stddef.h>

// Makes cJSON allocate through galloc, and free through jsonFree().
void jsonHooksInstall(void);
// The next cJSON allocations (until jsonArenaPause()) go into the arena.
void jsonArenaBegin(void);
// cJSON allocates through galloc again; the arena keeps what it holds.
void jsonArenaPause(void);
// Ends a jsonArenaBegin(); the outermost one empties the arena.
void jsonArenaEnd(void);
// Whether `p` lies in the arena.
int jsonArenaOwns(const void *p);
// cJSON's free: nothing for the arena's memory, gfree() for the rest.
void jsonFree(void *p);

#endif // NARVAL_JSON_ARENA_H_
