#ifndef NARVAL_PROJECT_TYPES_H_
#define NARVAL_PROJECT_TYPES_H_

/**
 * @file project_types.h
 * @brief One project narval knows about (see project.h).
 * @details A Project carries its own copy of the settings, hence config_types.h.
 * Split out of data.h, which includes it.
 */

#include "lisp/lisp.h"
#include "core/config_types.h"

/**
 * @brief One project narval knows about, found by its markers or read
 * back from ~/.narval/projects. See project.h.
 */
typedef struct
{
    char* root;          // absolute, '/' separators, no trailing slash
    int trusted;         // its .narval/init.lisp may run (project-trust)
    int opened;          // made current at least once this session
    int removed;         // forgotten (project-remove): not listed or saved
    int has_config_env;  // config_env holds its evaluated .narval/init.lisp
    Lisp config_env;     // the global env extended with the project's own table
    long last_used;      // larger is more recent; orders ~/.narval/projects
    struct const_t constantes; // the settings while it's the current project
} Project;

/**
 * @brief One place the cursor jumped away from (see jumplist.h).
 */
typedef struct
{
    char* path; // galloc'd, absolute
    int line;   // 0-based
    int col;    // 0-based, in characters
} JumpEntry;

/**
 * @brief The jump list: where LSP jumps (definition, references, ...) came from,
 * so CTRL-o goes back. entries[0..pos) are behind, entries[pos..count) ahead; pos == count at the tip.
 */
typedef struct
{
    JumpEntry* entries;
    int count;
    int capacity;
    int pos; // the entry the last back/forward landed on; count when at the tip
} JumpList;

#endif // NARVAL_PROJECT_TYPES_H_
