# Source map

Every file, what it is for, and the functions to grep for. Line counts are from the branch
`refactor/modularize`, after the split (phases 0 to 3 of [SPLIT-PLAN](SPLIT-PLAN.md); the version is
4.2.0). **"E refs"** is how many times the file touches the global `E.` — a rough measure of how
entangled a file is with the rest (0 means it is a leaf you can lift out easily).

Sizes at a glance: `src/*.c` is about 38,917 lines in 70 files, plus 2,900 for the GUI and 5,400 for
the two OS layers; `include/` is 10,910, of which 5,500 are the vendored Lisp (`lisp.h`, `lisp_lib.h`);
cJSON adds 3,200. Without the vendored code the editor is roughly 36,000 lines of C in `src/` and
4,700 in headers. Tests are 4,500 lines of C plus 1,600 of Python; the bundled Lisp packages are 6,000.
No file in `src/*.c` is over 2,900 lines now (`builtins.c` was 4,170 and `completion.c` 3,828); the
largest of the editor's own are `dap.c` (2,000) and `lsp_requests.c` (1,400).

## The libraries

The code is built as five static libraries. Each knows only itself and the ones listed before it; `narval-lisp`
and `narval-term` do not know each other, and the editor, `narval-core`, may use all of them. `tools/check_layers.sh` checks the `#include`s and that
none uses the global `E`; three tests (`link-base`, `link-lisp`, `link-term`) link each library by itself,
so a call upwards is an undefined reference. Both run in `meson test`.

| library | files | what it is |
|---|---|---|
| `narval-os` | `src/os/os_posix.c` or `os_win32.c` | the operating system, behind `include/os.h` (checked by `tools/check_os_boundary.sh`) |
| `narval-base` | `gutils.c`, `utils.c`, `append_buffer.c`, `cJSON.c`, `jsonrpc_stream.c`, `subprocess.c`, `project_files.c`, `utf8.c`, `debug_log.c`, `text_rows.c` | allocation, strings and UTF-8, JSON and its stream, subprocesses, the debug log, rows of text: nothing of the editor |
| `narval-lisp` | `lisp_impl.c` (`lisp.h`, `lisp_lib.h`) | the interpreter; takes its allocator from base |
| `narval-term` | `screen_driver.c`, `ansi_parser.c`, `term_render.c`, `screen_diff.c` | the terminal: where the screen is, the ANSI parser on a `TermScreen`, SGR text, the diff of frames |
| `narval-core` | everything else in `src/` | the editor: buffers, panes, input, output, the LSP and DAP clients, Lisp builtins, projects, the daemon |

`narval-gui` (SDL3) is built on top of the same `narval-core`.

## Top level

| path | what |
|---|---|
| `main.c` | `main()`: argument parsing, the four start modes, startup order, teardown. Defines `EditorConfig E`. Built twice (terminal; GUI with `-DNARVAL_GUI`) |
| `meson.build`, `meson_options.txt` | targets, tests, install rules. Options: `-Dgui=auto/enabled/disabled`, `-Dfuzzers=true` |
| `config/init.lisp` | the **default config**: settings, prefixes, `add-package` list, ~170 `map-key` bindings, helper Lisp. Copied to `~/.narval/config/` on first run |
| `config/personal-config.lisp` | the user's override file, loaded last as the `personal-config` package |
| `packages/` | bundled Lisp packages (see [SUBSYSTEMS §7](SUBSYSTEMS.md#7-packages)) |
| `assets/` | `narval.txt` splash, fonts (DejaVu Sans Mono), icons |
| `test/` | unit tests (`test_*.c`), helpers (`test.c`, `test.h`), shell tests, `fuzz/` |
| `tools/` | `pty_harness.py`, `pty_tests.py` (46 end-to-end tests), `smoke_test.py`, `check_os_boundary.sh`, `check_galloc.sh`, `check_layers.sh`, sanitizer suppressions, icon generator |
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
| `include/data.h` | 134 | – | `EditorConfig E` and nothing else: the editor's one state struct. The types it holds are in the `*_types.h` headers it includes; a file that only needs a type includes that header, not this one. Seen by 45 of 71 translation units (they use `E`) |
| `include/text_types.h` | 66 | – | `Utf8Char`, `Row`, `TermCellAttr`, `ContextBuffer`: text as plain data (base layer) |
| `include/term_types.h` | 97 | – | the terminal emulator's state (`TermParserState`) and `TermScreen`, the view it draws on |
| `include/layout_types.h` | 60 | – | `EditorPane`, `ScreenLayout` |
| `include/syntax_types.h` | 75 | – | `LanguageSyntax` and the highlight rules |
| `include/config_types.h` | 94 | – | `const_t` (the settings), `Theme`, key-binding, hook and prefix records |
| `include/project_types.h` | 30 | – | `Project` |
| `include/lsp_types.h` | 208 | – | `LspClient`, diagnostics, symbols, hints, server configs |
| `include/popup_types.h` | 82 | – | the popup structs: completion, buffer switcher, list popup, file finder, LSP info |
| `include/buffer_types.h` | 239 | – | `Buffer`, undo entries, the buffer enums |
| `include/define.h` | 138 | – | constants (LSP limits, debounce times), **key codes** (`ARROW_UP`, `MOD_KEY`, `FUNCTION_KEY`, mouse keys), mouse/modifyOtherKeys escape strings, `NARVAL_VERSION` |
| `src/init.c` | 745 | 142 | `initBuiltins` (calls each `builtins_*.c` file's `…RegisterBuiltins`), `initEditor`, `deInitEditor`, config load and **reload** (`editorReloadConfig`), emergency bindings, theme defaults, `seedUserDir` |
| `src/editor_op.c` | 377 | 41 | **`editorRunLoop`**, `editorTick`, `editorWatchStreams`/`editorHandleStreams`, `editorApplyScreenSize`, status message, clipboard, `editorGetCwd` |
| `src/input.c` | 780 | 61 | **`editorProcessKeypress`**, `executeKeyBind`, `editorPrompt`/`editorPromptEx`, TAB completion (`fileCompletionMatches`), mouse defaults, `editorMoveCursor` |
| `src/terminal.c` | 448 | 1 | raw mode, `die`, **key naming** (`keyToString`, `keyMake`, `keySplit`, `keyFallback`, `keyEscapeSequence`, `keyCanonicalName`), `editorReadKey` |
| `src/key_reader.c` | 448 | 5 | **`readUtf8Char`** (`key_reader.h`): bytes from the screen driver → one key (escape sequences, mouse reports, modified keys) |
| `src/screen_driver.c` | 60 | 0 | the `ScreenDriver` indirection (`screen_driver.h`: `screenWrite`, `screenReadKeys`, `screenWait`, `screenSize`): the terminal, a daemon window or the GUI window. Term layer |
| `src/utf8.c` | 599 | 0 | `Utf8Char` strings: conversion, comparison, formatting, display widths (CJK and emoji take two columns). Base layer |
| `src/output.c` | 1101 | 55 | **`editorRefreshScreen`**, `editorDrawPane`, gutter geometry, `editorScroll`, sticky rows, `paneFitShownBuffer`, `screenFrameChanged` cache |
| `src/screen_diff.c` | 583 | 0 | writes only the changed rows of a frame (`screenDiffWrite`), per-window copies for the daemon. Term layer |
| `src/append_buffer.c` | 31 | 0 | `abAppend`: the growable output buffer behind every frame. Base layer |
| `src/split_screen.c` | 668 | 141 | the pane array: split, close, sidebar, resize, per-pane cursors, terminal size sync. The most `E`-entangled file |
| `src/status_bar.c` | 610 | 32 | segment-based bar; `status-bar-*` builtins |
| `src/which_key.c` | 822 | 74 | which-key panel; the M-x command list and matching (`whichKeyBuildCommandList`, `whichKeyCommandPick`) |
| `src/popup_ui.c` | 422 | 12 | theme-derived popup styling shared by all popups |
| `src/list_popup.c` | 348 | 91 | `editor-list-popup` |
| `src/buffer_switcher.c` | 152 | 19 | `CTRL-x b` |
| `src/file_finder.c` | 615 | 18 | `find-file`: snapshot + fuzzy match |
| `src/describe.c` | 219 | 15 | `describe-key`, `key-bindings`, `describe-function` |
| `src/macro.c` | 154 | 4 | keyboard macros |
| `src/replace.c` | 330 | 2 | query-replace, one buffer or whole project |

## Core: buffers and files

| file | lines | E refs | role · key functions |
|---|---:|---:|---|
| `src/buffer.c` | 1142 | 41 | the text model's core: `bufferCreate/Close/Switch/Save/Free`, the row and character primitives everything edits through (`bufferInsertRow`, `bufferInsertChar`, `rowSplitAt`, ...), `bufferTermScreen` |
| `src/buffer_undo.c` | 283 | 0 | **undo/redo**: the entries, grouping a run into one step, replaying it |
| `src/buffer_edit.c` | 228 | 0 | the region (mark to cursor), bulk insert, **`bufferApplyTextEdit`** (a list of text edits as one undoable step) |
| `src/buffer_find.c` | 277 | 0 | search forward and backward, the word under the cursor |
| `src/buffer_git.c` | 161 | 0 | branch name and the per-line added/modified/deleted gutter marks |
| `src/buffer_lsp.c` | 291 | 15 | which server a buffer belongs to: `lspClientForBuffer`, `bufferMaybeStartLsp`, per-buffer sync |
| `include/buffer_internal.h` | 52 | – | the row, text and undo primitives the `buffer*.c` files share (not for the rest of the editor) |
| `src/file_io.c` | 620 | 11 | `editorOpen`, `editorSave` (temp + rename), reload, disk-change detection |
| `src/autosave.c` | 242 | 4 | autosave copies and recovery |
| `src/builtins_edit.c` | 708 | 2 | Lisp builtins that change text: the keystroke-level commands (`editor-insert-char`, `editor-paste`, `editor-kill-region`...) and the ones that read and edit directly (`buffer-insert-string`, `buffer-replace-range`, `buffer-local`...) |
| `src/syntax_highlighter.c` | 815 | 22 | generic `highlight_line` over registered `LanguageSyntax`; the block-comment state cache |

## Lisp layer

| file | lines | E refs | role |
|---|---:|---:|---|
| `include/lisp.h` | 3104 | – | vendored interpreter (Justin Meiners, MIT) with local changes (GC roots, mmap pages), plus three accessors (`lisp_global_env`, `lisp_error_port`, `lisp_set_error_port`). Declarations only, except in `lisp_impl.c` |
| `src/lisp_impl.c` | 23 | 0 | compiles the implementation half of `lisp.h` and `lisp_lib.h`, alone, in the library **narval-lisp** (without `-Wdeclaration-after-statement`, which the vendored code would trip a hundred times) |
| `include/lisp_lib.h` | 2421 | – | its Scheme standard library, generated |
| `src/builtins_core.c` | 716 | 103 | key bindings and prefixes (`map-key`, `add-prefix`), hooks, macros, quit, status messages, `load`, run a command by name; the tables' reload reset. `find_prefix` is public |
| `src/builtins_move.c` | 612 | 7 | cursor movement, go to line, the buffer-find family, project search and query-replace wrappers, scrolling, mouse reports, pane geometry |
| `src/builtins_buffers.c` | 813 | 14 | open/save/kill/switch buffers and panes, scratch and explorer buffers, terminal panes (`editor-open-terminal`, `terminal-run`), the prompt and list popup |
| `src/builtins_lsp.c` | 607 | 23 | the LSP builtins: server registration, definition, references, symbols, hover, rename, code actions, formatting, client state |
| `src/builtins_system.c` | 925 | 0 | files and paths, processes and the shell, strings, the debug log, the memory inspector (debug builds) |
| `src/builtins_syntax.c` | 449 | 25 | theme colours and the per-language syntax rules (`syntax-define-language`, `syntax-add-*`) |
| `src/builtins_debug.c` | 911 | 0 | the debugger's Lisp API |
| `src/config_load.c` | 394 | 14 | form-by-form loading, error list, environment snapshot/restore for reload |
| `src/lisp_gc.c` | 80 | 17 | **the GC roots** and the collect trigger |
| `src/settings.c` | 220 | 25 | the settings table, `describe-variable`, `settings` |
| `src/packages.c` | 685 | 0 | `add-package`, manifests, versions, data-file helpers |

## Language servers

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/lsp_client.c` | 957 | 11 | **the client**: server process start/stop, `initialize`, `Content-Length` framing, **dispatch of every message** the server sends, the diagnostics cache, the completion and resync debounces |
| `src/lsp_sync.c` | 468 | 3 | document sync: `didOpen`, `didChange` (whole text or the changed range), `didClose`, versions, URIs, UTF-8/UTF-16 columns |
| `src/lsp_requests.c` | 1384 | 16 | completion, definition, references, hover, signature help, rename, code actions, formatting; applying the edits that come back (`applyWorkspaceEdit`) |
| `src/lsp_symbols.c` | 1100 | 6 | document/workspace symbols (outline, sticky scroll, breadcrumbs), inlay hints, macro expansion, struct layout, call hierarchy |
| `include/lsp_internal.h` | 66 | – | what the four `lsp_*.c` files share (`lsp_send`, `lsp_track_pending`, the URI and position helpers, ...); not for the rest of the editor |
| `include/completion.h` | 149 | – | the **public** LSP client API (the header kept its old name) |
| `src/lsp_ui.c` | 967 | 27 | completion/hover popups, diagnostics list and inline text, enclosing-symbol lookup for sticky scroll |
| `src/lsp_install.c` | 417 | 1 | install-a-missing-server flow |
| `src/jsonrpc_stream.c` | 118 | 0 | Content-Length framing, shared with DAP. Base layer |
| `src/cJSON.c` | 2875 | 0 | vendored JSON |

## Debugger

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/dap.c` | 2027 | 10 | DAP client, sessions, stack/variables/watches, adapter table |
| `src/breakpoints.c` | 375 | 0 | editor-wide breakpoint store, persistence, edit tracking |
| `src/debug_ui.c` | 600 | 8 | `*debug*` panel, gutter marks, inline values |
| `src/builtins_debug.c` | 911 | 0 | Lisp API |

## Terminal panes and processes

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/pty_session.c` | 81 | 0 | spawn and close a pty for a terminal buffer, forward keys |
| `src/ansi_parser.c` | 1131 | 0 | terminal output → `Row`s on a `TermScreen` (a terminal `Buffer` lends one with `bufferTermScreen`; the GUI keeps its own grid). Term layer |
| `src/term_render.c` | 95 | 0 | `Row`s → SGR text for drawing. Term layer |
| `src/subprocess.c` | 175 | 0 | run a program, capture output, with deadline and cap. Base layer |
| `src/async_process.c` | 157 | 4 | background processes with a Lisp callback |

## Projects

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/project.c` | 1245 | 107 | project detection, list, per-project config and settings, trust, LSP roots, `project-*` builtins |
| `src/project_search.c` | 920 | 6 | grep into `*search*`, jump to hit |
| `src/project_files.c` | 72 | 0 | file listing for finder and search. Base layer |

## Daemon

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/daemon.c` | 902 | 74 | `daemonMain`, `ClientView` swap, per-window loop |
| `src/daemon_client.c` | 229 | 0 | `narval -c`, `--kill`, starting the daemon |
| `src/daemon_frame.c` | 73 | 0 | frame encode/decode |

## GUI and OS

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/gui/gui_sdl.c` | 1935 | 14 | window, events, grid drawing, fonts, glyph cache, cursor glide |
| `src/gui/gui_draw.c`, `gui_draw.h` | 594 | 0 | box-drawing and block characters fitted to the cell |
| `src/gui/gui_font.c`, `gui_font.h` | 268 | 0 | locating a family's bold/italic faces |
| `src/os/os_window.c` | 119 | 0 | title bar colour (Objective-C runtime / DWM) |
| `include/os.h` | 549 | – | **the OS contract** |
| `src/os/os_posix.c` | 2069 | 0 | Linux, macOS, BSD |
| `src/os/os_win32.c` | 3213 | 0 | Windows 10 1809+ |

## Utilities and diagnostics

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/gutils.c` | 397 | 0 | **galloc**: tracked allocator, hash index, lock. Base layer |
| `src/utils.c` | 260 | 0 | `utilFormat`, `utilEnv`, `utilNarvalDir`, `utilDataDir`, `recalloc`... Base layer |
| `src/debug_log.c` | 287 | 0 | the log: the two rings kept in memory and `~/.narval/debug.log` (debug builds). Base layer |
| `src/debug_view.c` | 149 | 1 | the `*debug-log*` buffer (`debug_view.h`): open, follow, level, clear |
| `src/text_rows.c` | 61 | 0 | rows as plain memory (`text_rows.h`): the array's growth, a row made and freed (what `bufferInsertRow` and the terminal parser share). Base layer |
| `src/memory_inspector.c` | 681 | 2 | `*memory*` (debug builds) |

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
| `lisp_lib`, `utils`, `settings`, `config_reload`, `project_grep` | Lisp library, helpers, settings table, reload, grep |
| `jsonrpc_stream`, `daemon_frame` | framing |
| `gui` | the window, with SDL's dummy video driver |
| `smoke`, `pty-*` (46) | end to end in a pseudo-terminal through `pyte` |
| `os-boundary`, `galloc`, `layers`, `link-base`, `link-lisp`, `link-term` | the repository rules, as tests: no OS headers outside `src/os/`, every allocation through galloc, the library layering (by `#include` and by linking) |
