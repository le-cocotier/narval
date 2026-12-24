#ifndef NARVAL_PROJECT_H_
#define NARVAL_PROJECT_H_
#include "buffer/buffer_types.h"
#include "lisp/lisp.h"
#include <stddef.h>

// ─── Projects ───────────────────────────────────────────────────────────────
// A project is the nearest directory above a file that holds one of the
// project markers (.narval, .git, compile_commands.json, plus whatever
// (project-add-marker ...) adds). Every project narval has seen is
// remembered in ~/.narval/projects, most recently used first.
//
// The list of projects belongs to the whole process; which one is
// "current" follows the active pane's buffer. A buffer without a project
// (a terminal, *search*, a file outside any project) leaves the current
// project as it was.
//
// A project may carry its own config, <root>/.narval/init.lisp. It is
// only evaluated once the project is trusted (project-trust), since a
// cloned repository could otherwise run any Lisp, shell-run included. It
// runs in its own environment on top of the global one: a (define ...)
// there, TAB-LENGTH or LINE-NUMBERS for instance, only applies while one
// of the project's buffers is active.

// The directory holding a project's own config, and the file inside it.
#define PROJECT_CONFIG_DIR ".narval"
#define PROJECT_CONFIG_FILE "init.lisp"
// Its name before the editor was renamed from beluga: still a project
// marker, and its init.lisp is read when there's no .narval/init.lisp.
#define PROJECT_LEGACY_CONFIG_DIR ".beluga"

// Registers the project-* builtins. Called from initBuiltins(), before
// init.lisp loads, so the global config can already add markers.
void projectRegisterBuiltins(void);

// Loads ~/.narval/projects and makes the working directory's project
// current. Called once init.lisp has been evaluated and E.constantes read.
void projectInit(void);

// Frees the project list. Called from deInitEditor().
void projectFree(void);

// For a config reload (init.c): forgets the (project-add-marker ...)
// names, then, once init.lisp has loaded again, re-evaluates the
// .narval/init.lisp of each project opened this session and re-reads
// every project's settings.
void projectClearMarkers(void);
void projectReloadConfigs(void);

// Resolves `buffer`'s project (once) and makes it current. editorOpen()
// calls it before a file is read, so the file already loads with its
// project's settings (TAB-LENGTH expands tabs while loading).
void projectActivateForBuffer(Buffer *buffer);

// Follows the active pane: makes its buffer's project current. Cheap when
// nothing changed; called once per editorRunLoop() tick.
void projectSyncActive(void);

// Trades the buffer projectSyncActive() last saw for `other`: each daemon
// window has its own current project (daemon.c).
void projectSwapLastBuffer(int *other);

// Where language server `server` (its lsp-server command) starts for
// `buffer`'s file, in `out`. 1: start it there without asking (the
// project's LSP-ROOT, or what was answered before). 0: don't start it
// (LSP-ROOT #f, or declined before). -1: ask; `out` holds the root to
// suggest, the project's, or "" for a file outside any project.
// Makes the buffer's project current.
int projectLspRoot(Buffer *buffer, const char *server, char *out,
                   size_t out_size);

// The value project `index` (into E.projects) gives the Lisp variable `name`:
// its .narval/init.lisp's, else init.lisp's. 0 when neither defines it.
int projectSettingValue(int index, const char *name, Lisp *out);

// Remembers in ~/.narval/lsp-roots that `server` starts at `lsp_root` in
// `buffer`'s project, or with NULL that it doesn't. Nothing for a file
// outside any project.
void projectLspRemember(Buffer *buffer, const char *server,
                        const char *lsp_root);

// A message for the status line at the next tick, so that what else is said
// in the meantime (a project trusted, a file opened) doesn't hide it.
void projectNotice(const char *fmt, ...);

// The current project's root, or NULL when there is none. Owned by the
// project list.
const char *projectCurrentRoot(void);

// The current project's root, or the working directory without one, as a
// galloc'd string (free with gfree). NULL only if both are unavailable.
// What find-file, project-search, the open-file prompt and new terminals
// start from.
char *projectRootOrCwd(void);

#endif // NARVAL_PROJECT_H_
