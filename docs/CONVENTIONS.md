# Conventions and house rules

What the code consistently does, so new code reads like the old. Rules marked **[enforced]** fail the
build or `meson test`; the rest are habits you can see throughout the source. There is no
`.clang-format`, no `.editorconfig` and no `CLAUDE.md`: this file is the nearest thing to one.

## The rules that are enforced

1. **[enforced] The OS boundary.** Only `src/os/*.c` may include an OS header or use a platform `#ifdef`
   (`_WIN32`, `__APPLE__`, `__linux__`, ...). Everything else is C99 plus `src/os/os.h`. A POSIX call
   outside the OS layer fails to compile (`-std=c99`, no feature-test macros,
   `-Werror=implicit-function-declaration`); `tools/check_os_boundary.sh` catches headers and `#ifdef`s.
2. **[enforced] Every allocation goes through galloc.** `galloc`, `gcalloc`, `grealloc`, `gstrdup`, `gfree`.
   `malloc`, `calloc`, `realloc`, `free`, `strdup`, `getline`, ... outside `src/base/gutils.c` fail
   `tools/check_galloc.sh`. Memory a C API hands you (`realpath(path, NULL)`): copy it into a galloc
   block immediately and put `// galloc: raw` on that line. Macros capture `__FILE__`/`__LINE__`, so the
   memory inspector can open the line that allocated a block.
3. **[enforced] Declarations at the top of the function** (`-Wdeclaration-after-statement`). The compiler
   flags only part of it (not a declaration that opens a nested block or a `for` header), so keep to the
   rule by hand there too. The vendored Lisp interpreter is exempt: it is compiled alone, in `src/lisp/lisp_impl.c`
   (library `narval-lisp`), without the warning.
4. **[enforced by review and tests] Start programs from an argument vector**, never a shell string
   (`runArgvCapture`, `os_proc_spawn`, `async_process`). `shell-run` is the single deliberate exception.
5. **No new platform behaviour in two places.** If Linux and Windows differ, the difference lives behind
   `os.h` and both implementations ship in the same change.
6. **[enforced] The layers.** The code is built as libraries, each allowed to know only itself and the ones
   below it: `narval-os` < `narval-base` < (`narval-lisp`, `narval-term`) < `narval-core` (the editor). A file
   of `narval-base`, `-lisp` or `-term` may include only headers of its own layer and below, and may not use
   `E` or `extern EditorConfig E`. `tools/check_layers.sh` (test `layers`, strict) checks that, and the
   tests `link-base`, `link-lisp` and `link-term` link each library by itself, so a call upwards fails to
   build. A layer is its folder (`src/base/`, `src/lisp/`, `src/term/`): put a file there and it is checked; list it
   in `meson.build` too. A new *type* goes in a `*_types.h` header, not in `core/data.h`, which holds
   `EditorConfig` and nothing else.

## Naming

| thing | style | examples |
|---|---|---|
| C functions | camelCase with a **module prefix** | `bufferInsertChar`, `lspRequestHover`, `dapStart`, `projectInit`, `splitScreenSplitActive`, `whichKeyDraw`, `ptySessionSpawn`, `ansiParserFeed`, `screenWrite`, `keyToString`, `utilFormat`, `logInfo` |
| OS layer | `os_` + snake_case | `os_proc_spawn`, `os_term_size`, `os_path_to_slashes` |
| galloc | `g...` | `galloc`, `gfree`, `gReportMemory`, `gLock` |
| Types | PascalCase (older: `struct x_t`) | `EditorPane`, `LspClient`, `Utf8Char`, `Buffer` = `struct buffer_t` |
| Enums and macros | `UPPER_SNAKE` with a family prefix | `LSP_READY`, `DAP_STOPPED`, `FILE_BUFF`, `LSP_SYNC_DEBOUNCE_MS` |
| File-level statics | `s_` prefix | `s_settings`, `s_packages`, `s_reload_pending` |
| Lisp-callable C functions | `l_` prefix, or the command's own name | `l_editorSave`, `l_projectGrep`, `lspHover`, `editorQuit` |
| Lisp names | kebab-case; predicates end in `?` | `editor-save`, `project-root`, `package-loaded?` |
| Lisp settings | UPPER-KEBAB | `TAB-LENGTH`, `LSP-SIGNATURE-HELP` |
| Package-private Lisp helpers | `package--name` (double dash) | `python--delete-n-chars`, `editor--skip-to-word` |
| Hooks and prefixes | kebab-case strings | `"buffer-opened"`, `"debug-view"` |
| Files | `snake_case.c` / `.h` matching the module | `split_screen.c` / `split_screen.h` |
| Header guards | `NARVAL_X_H` (new), `X_H_` (older); both exist | `NARVAL_PROJECT_H_`, `BUFFER_H_` |
| Environment variables | `NARVAL_*` (legacy `BELUGA_*` still read) | `NARVAL_HOME`, `NARVAL_DATA_DIR` |

Legacy spellings you will meet and should **not** "fix" in passing, since the Lisp-visible names are
registered separately: `editorGetPaneWitdh`, `l_editorInserTab`. The editor was renamed from
**Beluga** to **Narval**: `~/.beluga`, `.beluga/init.lisp`, `BELUGA_*`, `beluga-version` and
`beluga-directory` all still work and must keep working.

## Layout and style

* **No formatter config.** Match the file you are in. Most of the code is attached braces, 2 spaces
  (`init.c`, `input.c`, `builtins_*.c`, `lsp_*.c`, `buffer*.c`); a few older files are Allman, 4 spaces
  (`terminal.c`, `ansi_parser.c`, `term_render.c`, `pty_session.c`, `utils.c`). Do not reformat a file you
  are only editing: it destroys `git blame`.
* Every file includes project headers from the source root, `#include "base/utf8.h"` (meson passes `-Isrc`), whether
  it is in `src/<folder>/`, in `test/` or `main.c`; system headers go with `<>`. There is no `include/` folder:
  a header sits beside its `.c` file.
* **Every `.c` that needs the editor state declares `extern EditorConfig E;`** near the top. It is not in
  a header, on purpose, so a file that doesn't mention `E` visibly doesn't use it (17 of the core files
  don't, which is what makes them easy to move or test).
* Vendored code (`lisp.h`, `lisp_lib.h`, `cJSON.c/.h`) keeps upstream style. Local changes to it are
  marked and rare.
* Strings: UTF-8 everywhere, paths with `/` (use `os_path_to_slashes` on anything the OS gave you).
  Editor text is `Utf8Char` arrays; convert with `utf8ToString` / `stringToUtf8` (the result is galloc'd:
  `gfree` it).

## Comments

The codebase explains **why**, at length, and records the bug that caused a rule. Keep that:

```c
/**
 * @brief One sentence of what it does.
 * @details What a caller must know: invariants, ordering, who frees what, what it
 * deliberately doesn't do. If a bug taught you this, say which one.
 * @param ... @return ...
 */
```

* Section banners: `// ─── Name ───...` in `.c` files, a `/*** ... ***/` block for the big divisions.
* A header comment per file: `@file`, `@brief`, `@details` (see `daemon.c`, `dap.c`, `lisp_gc.h` for good ones).
* Open work is **not** a `TODO:` in code. Write `TODO(TODO.md): short pointer` and put the detail in
  `TODO.md` under the right heading with a `[bug]`, `[debt]` or `[feature]` tag. Locations are given as
  file + function, never line numbers.
* Doxygen is configured (`Doxyfile`); output goes to `doc/` (ignored).

## Error handling and messages

* **Lisp builtins** never crash: bad arguments set `*e = LISP_ERROR_ARG_TYPE` (or `..._TOO_FEW_ARGS`) and
  return `lisp_null()`. Missing optional things are `#f`/empty, not errors (`(line-text n)` out of range
  gives `""`).
* **C functions** return `0` / `-1` (or a count), and say why through `editorSetStatusMessage` (shown *and*
  logged) or `editorShowStatus` (shown only, for what is redrawn as you type or move).
* **Logging:** `logError`, `logWarn`, `logInfo`, `appDebug` (debug level), `appTrace` (only to the file in
  `APP_DEBUG`, for per-keystroke noise). They are safe at any time, even before init.
* **Config and package errors** go through `configReportError`: recorded with file and line, shown once
  at the end of startup, never fatal.
* `die()` (noreturn) is for startup failures only (`HOME` unset, out of memory). A running editor
  degrades instead of exiting: a hook that errors is logged, a server that stalls is stopped,
  an adapter that dies ends its session.
* **Never block the loop.** The tick is 50 ms. Anything slow is a separate process read through a
  stream, or has a hard deadline and output cap (`runArgvCapture*`). The few synchronous waits that exist
  are documented where they are.

## Lisp-side conventions (config and packages)

* A package is `package.lisp` (manifest) + `init.lisp`. Bundled packages carry the comment
  `;; Bundled with narval: its version is the editor's.` and no version of their own.
* Define prefixes before binding under them; bind language-specific keys with the extension argument;
  keep helper names prefixed with the package (`pkg--helper`).
* Plain recursion beats `dotimes` in packages: the in-tree comments note that `dotimes` bodies only
  reliably call C builtins, not user lambdas. Wrap multi-form bodies in `(begin ...)`.
* Hooks take a lambda or a symbol bound to one, **not** the quoted-list form `map-key` accepts.
* Never assume a package is installed; check `(package-loaded? "name")` or the result of `add-package`.

## Tests

* One unit test per module (`test/test_<module>.c`), `CHECK`-style (record and keep going), built from the
  same code as the editor (`narval-core`). New behaviour gets a test in the same change.
* End-to-end tests drive a real `narval` in a pseudo-terminal and assert on the **screen** (`pyte`),
  with a watchdog; they skip, not fail, when an optional tool (`gdb`, `vim`) is missing.
* A bug found by the fuzzer becomes a corpus file; a bug found by hand becomes a test first.

## Things that look like mistakes and are not

* `E.screenrows` is the terminal height **minus 2** (the status and message bars).
* `EXPLORER_BUFF` is not about the explorer: it is the type of every read-only scratch buffer.
* `src/lsp/completion.h` is the public API of the whole LSP client (`lsp_client.c`, `lsp_sync.c`, `lsp_requests.c`,
  `lsp_symbols.c`); the name is from when it was one file `completion.c`. `test_completion.c` tests something
  else (prompt TAB completion).
* `no-prefix` must stay prefix id 0, and ids 1–3 (`search`, `*`, `memory`) are created in C: code
  elsewhere hardcodes `E.prefix_state = 0`.
* `Row.characters` holds characters, not bytes, so `x` is neither a byte offset nor a screen column.
* Key bindings store the **evaluated** command; a GC that doesn't know them would free them
  (`lisp_gc.c`).
* `editorRunLoop` polls the window size every tick instead of handling SIGWINCH (Windows has none).
* `E.dirty` is recomputed from the buffers on each key; the buffer's own `dirty` and `edit_seq` are the sources.
* The Windows build is static, with a UTF-8 manifest so `fopen` takes UTF-8 paths like Unix.
* `Release` binaries still carry `-g`.

## Language and tone

Code, comments, commit messages and docs are in English. Giorgio writes to Claude in English or French;
reply in the language used.
