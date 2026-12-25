#ifndef NARVAL_LSP_COMPILE_H_
#define NARVAL_LSP_COMPILE_H_

/**
 * @file lsp_compile.h
 * @brief A project's compile commands, from its settings to clangd.
 * @details clangd needs to know how a file is compiled (include paths, defines, standard), which otherwise means
 * a compile_commands.json it can find or a .clangd written by hand. A project's .narval/init.lisp says it instead:
 *
 *     (define COMPILE-FLAGS "-Iinclude -DDEBUG -std=c11")  ; or a list, one string per argument
 *     (define COMPILE-COMMANDS "out/debug")                ; where compile_commands.json is
 *
 * and narval tells clangd over the protocol (workspace/didChangeConfiguration, compilationDatabaseChanges). No
 * file is written.
 */

#include "base/cJSON.h"
#include "buffer/buffer_types.h"
#include "lsp/lsp_types.h"

// ── What the client calls ────────────────────────────────────────────────────
// Before a didOpen of `buf`: clangd gets its command first, so it never
// parses the file without it.
void lspCompileBeforeOpen(LspClient *lsp, const struct buffer_t *buf);
// Every run-loop tick: sends the commands of the project's other files, a
// few at a time, and notices changed settings or a rewritten database.
void lspCompileTick(void);
// `lsp`'s server has (re)started or ended: it knows none of the commands.
void lspCompileForget(const LspClient *lsp);

// ── The parts, for the tests ─────────────────────────────────────────────────
typedef struct {
  char **items; // galloc'd strings
  int count;
} CompileArgs;

void compileArgsFree(CompileArgs *args);
// Splits a command line into its arguments: blanks, quotes and backslashes
// as a shell reads them, or with `windows` only quotes, and \" for a quote.
// 0 on OOM.
int compileArgsSplit(const char *line, int windows, CompileArgs *out);
// The paths of -I, -isystem, -include, ... made absolute from `root` (and
// "~/" expanded): a compile command may run in another directory.
void compileArgsResolve(CompileArgs *args, const char *root);
// `path` made absolute from `dir`, "." and ".." resolved lexically. galloc'd.
char *compilePath(const char *dir, const char *path);

typedef struct {
  char *file; // absolute
  char *directory;
  CompileArgs args; // the compiler, then its arguments, without the file
  int order;        // where it was in the file
} CompileEntry;

typedef struct {
  CompileEntry *entries;
  int count; // sorted by file, each file once
} CompileDb;

// Reads a compile_commands.json's text; `dir` is where the file is. How
// many entries, or -1 when it isn't one.
int compileDbParse(const char *json, const char *dir, int windows, CompileDb *out);
void compileDbFree(CompileDb *db);
// The entry to compile `file` with: its own, else (a header, a new file) the
// one closest to it. NULL for an empty database.
const CompileEntry *compileDbFind(const CompileDb *db, const char *file);
// {"workingDirectory": ..., "compilationCommand": [...]} for `file`: `entry`'s
// command (NULL: plain clang, run from `root`) with `flags`, then `includes`
// (or NULL), added, and without the options only gcc knows. A first flag that
// isn't an option is the compiler. `cxx`: a .h is C++.
cJSON *compileCommandJson(const CompileEntry *entry, const CompileArgs *flags, const CompileArgs *includes,
                          const char *root, const char *file, int cxx);

// Is it a gcc for another machine, by its name (arm-none-eabi-gcc)? Its
// headers aren't where clangd looks.
int compileIsCross(const char *compiler);
// The include directories in what `gcc -E -v -` printed, as -isystem flags,
// but the one with gcc's own stddef.h.
void compileIncludesParse(const char *output, CompileArgs *out);

#endif // NARVAL_LSP_COMPILE_H_
