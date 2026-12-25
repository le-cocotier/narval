# Source map

Every file, what it is for, and the functions to grep for. Line counts are from the branch
`refactor/modularize`, after the split (phases 0 to 3 of [SPLIT-PLAN](SPLIT-PLAN.md); the version is
4.2.0). **"E refs"** is how many times the file touches the global `E.` — a rough measure of how
entangled a file is with the rest (0 means it is a leaf you can lift out easily).

Sizes at a glance: the editor's `.c` files in `src/` (outside `src/os/` and `src/gui/`) are about 38,900 lines in
70 files, plus 2,900 for the GUI and 5,400 for the two OS layers; the headers beside them are 11,000, of which
5,500 are the vendored Lisp (`lisp.h`, `lisp_lib.h`); cJSON adds 3,200. Without the vendored code the editor is
roughly 36,000 lines of C and 4,700 in headers. Tests are 4,500 lines of C plus 1,600 of Python; the bundled Lisp
packages are 6,000. No `.c` file is over 2,900 lines now (`builtins.c` was 4,170 and `completion.c` 3,828); the
largest of the editor's own are `dap.c` (2,000) and `lsp_requests.c` (1,400).

## The folders and the libraries

Everything is under `src/`, in one folder per topic, **each header beside its `.c` file**; there is no `include/`
folder. A file includes project headers from the source root, `#include "base/utf8.h"` (meson passes `-Isrc`);
`main.c` is the one file outside `src/`, and `test/` holds the tests.

Four folders are libraries; the rest are parts of the editor, `narval-core`, grouped by what they are about. A
library knows only itself and the libraries listed before it (`lisp` and `term` do not know each other), and the
editor may use all of them. `tools/check_layers.sh` checks the `#include`s of `base/`, `lisp/` and `term/` and that
none uses the global `E`; three tests (`link-base`, `link-lisp`, `link-term`) link each library by itself, so a
call upwards is an undefined reference. Both run in `meson test`.

| folder | part of | what is in it |
|---|---|---|
| `src/os/` | library `narval-os` | the operating system behind `os.h`: `os_posix.c` or `os_win32.c`, and `os_window.c` for the GUI's title bar (checked by `tools/check_os_boundary.sh`) |
| `src/base/` | library `narval-base` | allocation (`gutils.c`, `galloc.h`), `utils`, `utf8`, `text_rows`, `append_buffer`, `cJSON`, `jsonrpc_stream`, `subprocess`, `project_files`, `debug_log`, and `define.h`, `text_types.h`: nothing of the editor |
| `src/lisp/` | library `narval-lisp` | the interpreter: `lisp.h`, `lisp_lib.h`, `lisp_impl.c`; takes its allocator from base |
| `src/term/` | library `narval-term` | the terminal: `screen_driver`, `ansi_parser` (on a `TermScreen`), `term_render`, `screen_diff` |
| `src/core/` | `narval-core` | the editor's state (`data.h`) and run loop, input and output, key reading, `init`, configuration and settings, files, autosave, macros, `describe` |
| `src/buffer/` | `narval-core` | the text model: `buffer.c` and its `buffer_undo/edit/find/git`, the syntax highlighter, query-replace |
| `src/ui/` | `narval-core` | panes (`split_screen`), the status bar, which-key, the popups, the file finder, the buffer switcher |
| `src/builtins/` | `narval-core` | the Lisp API, one `builtins_*.c` file per topic, and `builtins.h` |
| `src/lsp/` | `narval-core` | the language-server client (`lsp_client`, `lsp_sync`, `lsp_requests`, `lsp_symbols`), its popups, the installer, `buffer_lsp.c`, `completion.h` |
| `src/dap/` | `narval-core` | the debugger client, breakpoints, the debug panel |
| `src/project/` | `narval-core` | projects, project search, packages |
| `src/process/` | `narval-core` | terminal panes (`pty_session`) and background processes (`async_process`) |
| `src/daemon/` | `narval-core` | daemon mode: the daemon, its client, the frame format |
| `src/diagnostics/` | `narval-core` | narval looking at itself: the memory inspector, the `*debug-log*` buffer |
| `src/gui/` | `narval-gui` | the SDL3 window, built on top of `narval-core` |

## Top level

| path | what |
|---|---|
| `main.c` | `main()`: argument parsing, the four start modes, startup order, teardown. Defines `EditorConfig E`. Built twice (terminal; GUI with `-DNARVAL_GUI`) |
| `meson.build`, `meson_options.txt` | targets, tests, install rules. Options: `-Dgui=auto/enabled/disabled`, `-Dfuzzers=true` |
| `config/init.lisp` | the **default config**: settings, prefixes, `add-package` list, ~170 `map-key` bindings, helper Lisp. Copied to `~/.narval/config/` on first run |
| `config/personal-config.lisp` | the user's override file, loaded last as the `personal-config` package |
| `packages/` | bundled Lisp packages (see [SUBSYSTEMS §7](SUBSYSTEMS.md#7-packages)) |
| `assets/` | `narval.txt` splash (the same screen in two sizes, see `src/ui/splash.c`), fonts (DejaVu Sans Mono), icons |
| `test/` | unit tests (`test_*.c`), helpers (`test.c`, `test.h`), shell tests, `fuzz/` |
| `tools/` | `pty_harness.py`, `pty_tests.py` (48 end-to-end tests), `smoke_test.py`, `check_os_boundary.sh`, `check_galloc.sh`, `check_layers.sh`, sanitizer suppressions, icon generator |
| `install.sh`, `install.ps1` | source installers (`--debug`, `--dev`, `-DebugBuild`...) |
| `packaging/` | `.deb`/`.rpm` (`linux/`), macOS `.app`, Windows zip, source tarball, `.desktop` file |
| `windows/` | resource files and the UTF-8 manifest for `narval.exe` / `narval-gui.exe` |
| `cross/` | meson cross files (`mingw-w64.ini`, `wine.ini`) |
| `site/` | the project website (published by `.github/workflows/pages.yml`) |
| `.gitea/workflows/`, `.github/workflows/` | CI and release pipelines |
| `narval.wiki/` | the wiki, **its own git repository**, ignored by this one |
| `TODO.md` | the one list of open work; code points to it with `TODO(TODO.md):` |
| `Doxyfile` | Doxygen config (output goes to `doc/`, which is gitignored) |

## Core: state, loop, input, output

| file | lines | E refs | role · key functions |
|---|---:|---:|---|
| `src/core/data.h` | 134 | – | `EditorConfig E` and nothing else: the editor's one state struct. The types it holds are in the `*_types.h` headers it includes; a file that only needs a type includes that header, not this one. Seen by 45 of 71 translation units (they use `E`) |
| `src/base/text_types.h` | 66 | – | `Utf8Char`, `Row`, `TermCellAttr`, `ContextBuffer`: text as plain data (base layer) |
| `src/term/term_types.h` | 97 | – | the terminal emulator's state (`TermParserState`) and `TermScreen`, the view it draws on |
| `src/ui/layout_types.h` | 60 | – | `EditorPane`, `ScreenLayout` |
| `src/buffer/syntax_types.h` | 75 | – | `LanguageSyntax` and the highlight rules |
| `src/core/config_types.h` | 94 | – | `const_t` (the settings), `Theme`, key-binding, hook and prefix records |
| `src/project/project_types.h` | 30 | – | `Project` |
| `src/lsp/lsp_types.h` | 208 | – | `LspClient`, diagnostics, symbols, hints, server configs |
| `src/ui/popup_types.h` | 82 | – | the popup structs: completion, buffer switcher, list popup, file finder, LSP info |
| `src/buffer/buffer_types.h` | 239 | – | `Buffer`, undo entries, the buffer enums |
| `src/base/define.h` | 138 | – | constants (LSP limits, debounce times), **key codes** (`ARROW_UP`, `MOD_KEY`, `FUNCTION_KEY`, mouse keys), mouse/modifyOtherKeys escape strings, `NARVAL_VERSION` |
| `src/core/init.c` | 745 | 142 | `initBuiltins` (calls each `builtins_*.c` file's `…RegisterBuiltins`), `initEditor`, `deInitEditor`, config load and **reload** (`editorReloadConfig`), emergency bindings, theme defaults, `seedUserDir` |
| `src/core/editor_op.c` | 377 | 41 | **`editorRunLoop`**, `editorTick`, `editorWatchStreams`/`editorHandleStreams`, `editorApplyScreenSize`, status message, clipboard, `editorGetCwd` |
| `src/core/input.c` | 780 | 61 | **`editorProcessKeypress`**, `executeKeyBind`, `editorPrompt`/`editorPromptEx`, TAB completion (`fileCompletionMatches`), mouse defaults, `editorMoveCursor` |
| `src/core/terminal.c` | 448 | 1 | raw mode, `die`, **key naming** (`keyToString`, `keyMake`, `keySplit`, `keyFallback`, `keyEscapeSequence`, `keyCanonicalName`), `editorReadKey` |
| `src/core/key_reader.c` | 448 | 5 | **`readUtf8Char`** (`key_reader.h`): bytes from the screen driver → one key (escape sequences, mouse reports, modified keys) |
| `src/term/screen_driver.c` | 60 | 0 | the `ScreenDriver` indirection (`screen_driver.h`: `screenWrite`, `screenReadKeys`, `screenWait`, `screenSize`): the terminal, a daemon window or the GUI window. Term layer |
| `src/base/utf8.c` | 599 | 0 | `Utf8Char` strings: conversion, comparison, formatting, display widths (CJK and emoji take two columns). Base layer |
| `src/core/output.c` | 1101 | 55 | **`editorRefreshScreen`**, `editorDrawPane`, gutter geometry, `editorScroll`, sticky rows, `paneFitShownBuffer`, `screenFrameChanged` cache |
| `src/term/screen_diff.c` | 583 | 0 | writes only the changed rows of a frame (`screenDiffWrite`), per-window copies for the daemon. Term layer |
| `src/base/append_buffer.c` | 31 | 0 | `abAppend`: the growable output buffer behind every frame. Base layer |
| `src/ui/split_screen.c` | 668 | 141 | the pane array: split, close, sidebar, resize, per-pane cursors, terminal size sync. The most `E`-entangled file |
| `src/ui/status_bar.c` | 610 | 32 | segment-based bar; `status-bar-*` builtins |
| `src/ui/which_key.c` | 822 | 74 | which-key panel; the M-x command list and matching (`whichKeyBuildCommandList`, `whichKeyCommandPick`) |
| `src/ui/popup_ui.c` | 422 | 12 | theme-derived popup styling shared by all popups |
| `src/ui/list_popup.c` | 348 | 91 | `editor-list-popup` |
| `src/ui/buffer_switcher.c` | 152 | 19 | `CTRL-x b` |
| `src/ui/file_finder.c` | 615 | 18 | `find-file`: snapshot + fuzzy match |
| `src/core/describe.c` | 219 | 15 | `describe-key`, `key-bindings`, `describe-function` |
| `src/core/macro.c` | 154 | 4 | keyboard macros |
| `src/buffer/replace.c` | 330 | 2 | query-replace, one buffer or whole project |

## Core: buffers and files

| file | lines | E refs | role · key functions |
|---|---:|---:|---|
| `src/buffer/buffer.c` | 1142 | 41 | the text model's core: `bufferCreate/Close/Switch/Save/Free`, the row and character primitives everything edits through (`bufferInsertRow`, `bufferInsertChar`, `rowSplitAt`, ...), `bufferTermScreen` |
| `src/buffer/buffer_undo.c` | 283 | 0 | **undo/redo**: the entries, grouping a run into one step, replaying it |
| `src/buffer/buffer_edit.c` | 228 | 0 | the region (mark to cursor), bulk insert, **`bufferApplyTextEdit`** (a list of text edits as one undoable step) |
| `src/buffer/fold.c` | 432 | 0 | **code folding**: finding the indented blocks (`foldRangeAt`), the collapsed ones, and walking the visible rows (`foldNextVisible`, `foldVisibleBetween`, `foldVisibleOffset`) |
| `src/buffer/snippet.c` | 811 | 24 | **snippets**: the parser (`snippetParse`), `snippetInsert`, the session behind TAB / SHIFT-TAB, the stops following edits (`snippetNoteEdit`, called by the undo recorder) |
| `src/buffer/buffer_find.c` | 277 | 0 | search forward and backward, the word under the cursor |
| `src/buffer/buffer_git.c` | 161 | 0 | branch name and the per-line added/modified/deleted gutter marks |
| `src/lsp/buffer_lsp.c` | 291 | 15 | which server a buffer belongs to: `lspClientForBuffer`, `bufferMaybeStartLsp`, per-buffer sync |
| `src/buffer/buffer_internal.h` | 52 | – | the row, text and undo primitives the `buffer*.c` files share (not for the rest of the editor) |
| `src/core/file_io.c` | 620 | 11 | `editorOpen`, `editorSave` (temp + rename), reload, disk-change detection |
| `src/core/autosave.c` | 242 | 4 | autosave copies and recovery |
| `src/builtins/builtins_edit.c` | 708 | 2 | Lisp builtins that change text: the keystroke-level commands (`editor-insert-char`, `editor-paste`, `editor-kill-region`...) and the ones that read and edit directly (`buffer-insert-string`, `buffer-replace-range`, `buffer-local`...) |
| `src/buffer/syntax_highlighter.c` | 815 | 22 | generic `highlight_line` over registered `LanguageSyntax`; the block-comment state cache |

## Lisp layer

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/lisp/lisp.h` | 3104 | – | vendored interpreter (Justin Meiners, MIT) with local changes (GC roots, mmap pages), plus three accessors (`lisp_global_env`, `lisp_error_port`, `lisp_set_error_port`). Declarations only, except in `lisp_impl.c` |
| `src/lisp/lisp_impl.c` | 23 | 0 | compiles the implementation half of `lisp.h` and `lisp_lib.h`, alone, in the library **narval-lisp** (without `-Wdeclaration-after-statement`, which the vendored code would trip a hundred times) |
| `src/lisp/lisp_lib.h` | 2421 | – | its Scheme standard library, generated |
| `src/builtins/builtins_core.c` | 716 | 103 | key bindings and prefixes (`map-key`, `add-prefix`), hooks, macros, quit, status messages, `load`, run a command by name; the tables' reload reset. `find_prefix` is public |
| `src/builtins/builtins_move.c` | 612 | 7 | cursor movement, go to line, the buffer-find family, project search and query-replace wrappers, scrolling, mouse reports, pane geometry |
| `src/builtins/builtins_buffers.c` | 813 | 14 | open/save/kill/switch buffers and panes, scratch and explorer buffers, terminal panes (`editor-open-terminal`, `terminal-run`), the prompt and list popup |
| `src/builtins/builtins_lsp.c` | 607 | 23 | the LSP builtins: server registration, definition, references, symbols, hover, rename, code actions, formatting, client state |
| `src/builtins/builtins_system.c` | 925 | 0 | files and paths, processes and the shell, strings, the debug log, the memory inspector (debug builds) |
| `src/builtins/builtins_syntax.c` | 449 | 25 | theme colours and the per-language syntax rules (`syntax-define-language`, `syntax-add-*`) |
| `src/builtins/builtins_debug.c` | 911 | 0 | the debugger's Lisp API |
| `src/core/config_load.c` | 394 | 14 | form-by-form loading, error list, environment snapshot/restore for reload |
| `src/core/lisp_gc.c` | 80 | 17 | **the GC roots** and the collect trigger |
| `src/core/settings.c` | 220 | 25 | the settings table, `describe-variable`, `settings` |
| `src/project/packages.c` | 685 | 0 | `add-package`, manifests, versions, data-file helpers |

## Language servers

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/lsp/lsp_client.c` | 957 | 11 | **the client**: server process start/stop, `initialize`, `Content-Length` framing, **dispatch of every message** the server sends, the diagnostics cache, the completion and resync debounces |
| `src/lsp/lsp_sync.c` | 468 | 3 | document sync: `didOpen`, `didChange` (whole text or the changed range), `didClose`, versions, URIs, UTF-8/UTF-16 columns |
| `src/lsp/lsp_requests.c` | 1384 | 16 | completion, definition, references, hover, signature help, rename, code actions, formatting; applying the edits that come back (`applyWorkspaceEdit`) |
| `src/lsp/lsp_symbols.c` | 1100 | 6 | document/workspace symbols (outline, sticky scroll, breadcrumbs), inlay hints, macro expansion, struct layout, call hierarchy |
| `src/lsp/lsp_highlight.c` | 1370 | 1 | document highlights (the other uses of the word under the cursor) and semantic tokens: asked in the background, kept on the buffer, drawn over a rendered row by `output.c` |
| `src/lsp/lsp_compile.c` | 1043 | 9 | a project's compile commands (`COMPILE-FLAGS`, `COMPILE-COMMANDS`, `compile_commands.json`) sent to clangd |
| `src/lsp/lsp_internal.h` | 66 | – | what the four `lsp_*.c` files share (`lsp_send`, `lsp_track_pending`, the URI and position helpers, ...); not for the rest of the editor |
| `src/lsp/completion.h` | 149 | – | the **public** LSP client API (the header kept its old name) |
| `src/lsp/lsp_ui.c` | 967 | 27 | completion/hover popups, diagnostics list and inline text, enclosing-symbol lookup for sticky scroll |
| `src/lsp/word_completion.c` | 200 | 8 | completion from open buffers + project words, merged into / instead of the server's popup |
| `src/lsp/lsp_install.c` | 417 | 1 | install-a-missing-server flow |
| `src/base/jsonrpc_stream.c` | 118 | 0 | Content-Length framing, shared with DAP. Base layer |
| `src/base/cJSON.c` | 2875 | 0 | vendored JSON |

## Debugger

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/dap/dap.c` | 2027 | 10 | DAP client, sessions, stack/variables/watches, adapter table |
| `src/dap/breakpoints.c` | 375 | 0 | editor-wide breakpoint store, persistence, edit tracking |
| `src/dap/debug_ui.c` | 600 | 8 | `*debug*` panel, gutter marks, inline values |
| `src/builtins/builtins_debug.c` | 911 | 0 | Lisp API |

## Terminal panes and processes

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/process/pty_session.c` | 81 | 0 | spawn and close a pty for a terminal buffer, forward keys |
| `src/term/ansi_parser.c` | 1131 | 0 | terminal output → `Row`s on a `TermScreen` (a terminal `Buffer` lends one with `bufferTermScreen`; the GUI keeps its own grid). Term layer |
| `src/term/term_render.c` | 95 | 0 | `Row`s → SGR text for drawing. Term layer |
| `src/base/subprocess.c` | 175 | 0 | run a program, capture output, with deadline and cap. Base layer |
| `src/process/async_process.c` | 157 | 4 | background processes with a Lisp callback |

## Projects

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/project/project.c` | 1245 | 107 | project detection, list, per-project config and settings, trust, LSP roots, `project-*` builtins |
| `src/project/project_search.c` | 1278 | 8 | grep into `*search*` (smart case, untracked files, background `git grep`, says when a limit cut it short), jump to hit |
| `src/project/word_index.c` | 493 | 14 | the project's words (hash set, scanned a slice per tick) and the best-match picker |
| `src/project/session.c` | 783 | 30 | a project's session: open files, cursors and panes, saved and reopened; `session-*` builtins |
| `src/project/jumplist.c` | 193 | 4 | the **jump list**: where LSP jumps started, `jump-back` / `jump-forward` (ALT-a / ALT-z) |
| `src/project/compile.c` | 1601 | 56 | the build runner: one command streamed into `*compilation*`, errors to jump to, line shifting, the `compile-*` builtins and the `compilation-finished` hook |
| `src/project/compile_parse.c` | 660 | 0 | what one line of build output says: location (many formats), severity, make's directory changes, tab-aware columns. No editor state |
| `src/base/project_files.c` | 170 | 0 | file listing for finder and search. Base layer |

## Daemon

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/daemon/daemon.c` | 902 | 74 | `daemonMain`, `ClientView` swap, per-window loop |
| `src/daemon/daemon_client.c` | 229 | 0 | `narval -c`, `--kill`, starting the daemon |
| `src/daemon/daemon_frame.c` | 73 | 0 | frame encode/decode |

## GUI and OS

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/gui/gui_sdl.c` | 1935 | 14 | window, events, grid drawing, fonts, glyph cache, cursor glide |
| `src/gui/gui_draw.c`, `gui_draw.h` | 594 | 0 | box-drawing and block characters fitted to the cell |
| `src/gui/gui_font.c`, `gui_font.h` | 268 | 0 | locating a family's bold/italic faces |
| `src/os/os_window.c` | 119 | 0 | title bar colour (Objective-C runtime / DWM) |
| `src/os/os.h` | 549 | – | **the OS contract** |
| `src/os/os_posix.c` | 2069 | 0 | Linux, macOS, BSD |
| `src/os/os_win32.c` | 3213 | 0 | Windows 10 1809+ |

## Utilities and diagnostics

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/base/gutils.c` | 397 | 0 | **galloc**: tracked allocator, hash index, lock. Base layer |
| `src/base/utils.c` | 260 | 0 | `utilFormat`, `utilEnv`, `utilNarvalDir`, `utilDataDir`, `recalloc`... Base layer |
| `src/base/debug_log.c` | 287 | 0 | the log: the two rings kept in memory and `~/.narval/debug.log` (debug builds). Base layer |
| `src/diagnostics/debug_view.c` | 149 | 1 | the `*debug-log*` buffer (`debug_view.h`): open, follow, level, clear |
| `src/base/text_rows.c` | 61 | 0 | rows as plain memory (`text_rows.h`): the array's growth, a row made and freed (what `bufferInsertRow` and the terminal parser share). Base layer |
| `src/diagnostics/memory_inspector.c` | 681 | 2 | `*memory*` (debug builds) |

## Tests, by what they cover

| test | covers |
|---|---|
| `utf8`, `keys` | characters, widths, key naming and escape sequences |
| `buffer`, `macro` | edits, undo/redo, regions; macros |
| `ansi_parser`, fuzz `ansi_parser` | terminal parsing (a `Buffer` lends its `TermScreen`) |
| `os` | the OS layer's promises (files, paths, spawn) |
| `completion` | prompt TAB completion |
| `packages`, `package-manager` (`.sh`), `installed` (`.sh`) | manifests, versions; the manager end to end with `file://` git remotes; an installed narval's first start |
| `highlight` | syntax highlighter |
| `lsp_symbols`, `lsp_completion`, `lsp_start`, `lsp_install`, fuzz `lsp` | the LSP client with raw JSON |
| `breakpoints`, `dap`, `debug_log` | debugger store and client |
| `lisp_lib`, `utils`, `settings`, `config_reload`, `project_grep`, `session` | Lisp library, helpers, settings table, reload, grep |
| `jsonrpc_stream`, `daemon_frame` | framing |
| `gui` | the window, with SDL's dummy video driver |
| `smoke`, `pty-*` (48) | end to end in a pseudo-terminal through `pyte` |
| `os-boundary`, `galloc`, `layers`, `link-base`, `link-lisp`, `link-term` | the repository rules, as tests: no OS headers outside `src/os/`, every allocation through galloc, the library layering (by `#include` and by linking) |
