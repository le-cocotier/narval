# Source map

Every file, what it is for, and the functions to grep for. Line counts are from commit `38ac627`
(version 4.2.0). **"E refs"** is how many times the file touches the global `E.` — a rough measure
of how entangled a file is with the rest (0 means it is a leaf you can lift out easily).

Sizes at a glance: `src/*.c` is about 38,600 lines in 52 files, plus 2,900 for the GUI and 5,400 for
the two OS layers; `include/` is 10,500, of which 5,500 are the vendored Lisp (`lisp.h`, `lisp_lib.h`);
cJSON adds 3,200. Without the vendored code the editor is roughly 36,000 lines of C in `src/` and
4,700 in headers. Tests are 4,500 lines of C plus 1,600 of Python; the bundled Lisp packages are 6,000.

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
| `tools/` | `pty_harness.py`, `pty_tests.py` (46 end-to-end tests), `smoke_test.py`, `check_os_boundary.sh`, `check_galloc.sh`, sanitizer suppressions, icon generator |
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
| `include/data.h` | 944 | – | **the god header**: every shared type (`Utf8Char`, `Row`, `Buffer`, `EditorPane`, `LspClient`, `Project`, popups, `Theme`, `EditorConfig`). Included, directly or not, by ≥45 of 53 core files |
| `include/define.h` | 138 | – | constants (LSP limits, debounce times), **key codes** (`ARROW_UP`, `MOD_KEY`, `FUNCTION_KEY`, mouse keys), mouse/modifyOtherKeys escape strings, `NARVAL_VERSION` |
| `src/init.c` | 932 | 142 | `initBuiltins` (~200 `registerBuiltin` lines), `initEditor`, `deInitEditor`, config load and **reload** (`editorReloadConfig`), emergency bindings, theme defaults, `seedUserDir`. The only file that implements the Lisp interpreter |
| `src/editor_op.c` | 374 | 41 | **`editorRunLoop`**, `editorTick`, `editorWatchStreams`/`editorHandleStreams`, `editorApplyScreenSize`, status message, clipboard, `editorGetCwd` |
| `src/input.c` | 780 | 61 | **`editorProcessKeypress`**, `executeKeyBind`, `editorPrompt`/`editorPromptEx`, TAB completion (`fileCompletionMatches`), mouse defaults, `editorMoveCursor` |
| `src/terminal.c` | 485 | 1 | the `ScreenDriver` indirection (`screenWrite`, `screenReadKeys`, `screenWait`), raw mode, **key naming** (`keyToString`, `keyMake`, `keySplit`, `keyFallback`, `keyEscapeSequence`, `keyCanonicalName`), `editorReadKey` |
| `src/utf8.c` | 1088 | 3 | `Utf8Char` helpers, display widths, **`readUtf8Char`** (escape sequence → key, mouse reports, modified keys) |
| `src/output.c` | 1101 | 55 | **`editorRefreshScreen`**, `editorDrawPane`, gutter geometry, `editorScroll`, sticky rows, `paneFitShownBuffer`, `screenFrameChanged` cache |
| `src/screen_diff.c` | 582 | 0 | writes only the changed rows of a frame (`screenDiffWrite`), per-window copies for the daemon |
| `src/append_buffer.c` | 31 | 0 | `abAppend`: the growable output buffer behind every frame |
| `src/split_screen.c` | 900 | **179** | the pane array: split, close, sidebar, resize, per-pane cursors, terminal size sync. The most `E`-entangled file |
| `src/status_bar.c` | 609 | 32 | segment-based bar; `status-bar-*` builtins |
| `src/which_key.c` | 822 | 74 | which-key panel; the M-x command list and matching (`whichKeyBuildCommandList`, `whichKeyCommandPick`) |
| `src/popup_ui.c` | 421 | 12 | theme-derived popup styling shared by all popups |
| `src/list_popup.c` | 347 | 91 | `editor-list-popup` |
| `src/buffer_switcher.c` | 151 | 19 | `CTRL-x b` |
| `src/file_finder.c` | 614 | 18 | `find-file`: snapshot + fuzzy match |
| `src/describe.c` | 218 | 15 | `describe-key`, `key-bindings`, `describe-function` |
| `src/macro.c` | 153 | 4 | keyboard macros |
| `src/replace.c` | 330 | 2 | query-replace, one buffer or whole project |

## Core: buffers and files

| file | lines | E refs | role · key functions |
|---|---:|---:|---|
| `src/buffer.c` | 2315 | 55 | the text model: `bufferCreate/Close/Switch/Save/Free`, row and char edits, **undo/redo**, region and text edits (`bufferApplyTextEdit`), find, git info, **LSP server start and per-buffer sync** (`bufferMaybeStartLsp`, `lspClientForBuffer`) |
| `src/file_io.c` | 558 | 11 | `editorOpen`, `editorSave` (temp + rename), reload, disk-change detection |
| `src/autosave.c` | 242 | 4 | autosave copies and recovery |
| `src/builtins_edit.c` | 291 | 0 | Lisp builtins that read or edit text (`buffer-insert-string`, `buffer-replace-range`, `buffer-local`...) |
| `src/syntax_highlighter.c` | 815 | 22 | generic `highlight_line` over registered `LanguageSyntax`; the block-comment state cache |

## Lisp layer

| file | lines | E refs | role |
|---|---:|---:|---|
| `include/lisp.h` | 3086 | – | vendored interpreter (Justin Meiners, MIT) with local changes (GC roots, mmap pages) |
| `include/lisp_lib.h` | 2421 | – | its Scheme standard library, generated |
| `src/builtins.c` | **4199** | 174 | the grab-bag: key/prefix/hook builtins, movement, buffers/panes/scratch/explorer, theme, syntax rules, LSP builtins, project search wrappers, files/paths/processes, logging, macros. See [SPLIT-PLAN](SPLIT-PLAN.md) |
| `src/builtins_debug.c` | 878 | 0 | the debugger's Lisp API |
| `src/config_load.c` | 394 | 14 | form-by-form loading, error list, environment snapshot/restore for reload |
| `src/lisp_gc.c` | 79 | 17 | **the GC roots** and the collect trigger |
| `src/settings.c` | 219 | 25 | the settings table, `describe-variable`, `settings` |
| `src/packages.c` | 684 | 0 | `add-package`, manifests, versions, data-file helpers |

## Language servers

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/completion.c` | **3828** | 36 | **the whole LSP client**: process start, framing, dispatch, document sync, debounces, completion, hover, signature, definition, references, symbols, inlay hints, rename, format, code actions, macro expansion, struct layout, call hierarchy |
| `src/lsp_ui.c` | 967 | 27 | completion/hover popups, diagnostics list and inline text, enclosing-symbol lookup for sticky scroll |
| `src/lsp_install.c` | 416 | 1 | install-a-missing-server flow |
| `src/jsonrpc_stream.c` | 118 | 0 | Content-Length framing, shared with DAP |
| `src/cJSON.c` | 2875 | 0 | vendored JSON |

## Debugger

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/dap.c` | 2027 | 10 | DAP client, sessions, stack/variables/watches, adapter table |
| `src/breakpoints.c` | 375 | 0 | editor-wide breakpoint store, persistence, edit tracking |
| `src/debug_ui.c` | 599 | 8 | `*debug*` panel, gutter marks, inline values |
| `src/builtins_debug.c` | 878 | 0 | Lisp API |

## Terminal panes and processes

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/pty_session.c` | 81 | 0 | spawn and close a pty for a terminal buffer, forward keys |
| `src/ansi_parser.c` | 1104 | 0 | terminal output → `Row`s (also used by the GUI) |
| `src/term_render.c` | 95 | 0 | `Row`s → SGR text for drawing |
| `src/subprocess.c` | 175 | 0 | run a program, capture output, with deadline and cap |
| `src/async_process.c` | 157 | 4 | background processes with a Lisp callback |

## Projects

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/project.c` | 1244 | 107 | project detection, list, per-project config and settings, trust, LSP roots, `project-*` builtins |
| `src/project_search.c` | 920 | 6 | grep into `*search*`, jump to hit |
| `src/project_files.c` | 72 | 0 | file listing for finder and search |

## Daemon

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/daemon.c` | 902 | 74 | `daemonMain`, `ClientView` swap, per-window loop |
| `src/daemon_client.c` | 229 | 0 | `narval -c`, `--kill`, starting the daemon |
| `src/daemon_frame.c` | 73 | 0 | frame encode/decode |

## GUI and OS

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/gui/gui_sdl.c` | 1919 | 14 | window, events, grid drawing, fonts, glyph cache, cursor glide |
| `src/gui/gui_draw.c`, `gui_draw.h` | 594 | 0 | box-drawing and block characters fitted to the cell |
| `src/gui/gui_font.c`, `gui_font.h` | 268 | 0 | locating a family's bold/italic faces |
| `src/os/os_window.c` | 119 | 0 | title bar colour (Objective-C runtime / DWM) |
| `include/os.h` | 549 | – | **the OS contract** |
| `src/os/os_posix.c` | 2069 | 0 | Linux, macOS, BSD |
| `src/os/os_win32.c` | 3213 | 0 | Windows 10 1809+ |

## Utilities and diagnostics

| file | lines | E refs | role |
|---|---:|---:|---|
| `src/gutils.c` | 397 | 0 | **galloc**: tracked allocator, hash index, lock |
| `src/utils.c` | 260 | 0 | `utilFormat`, `utilEnv`, `utilNarvalDir`, `utilDataDir`, `recalloc`... |
| `src/debug_log.c` | 425 | 1 | the log rings and the `*debug-log*` buffer |
| `src/memory_inspector.c` | 681 | 2 | `*memory*` (debug builds) |

## Tests, by what they cover

| test | covers |
|---|---|
| `utf8`, `keys` | characters, widths, key naming and escape sequences |
| `buffer`, `macro` | edits, undo/redo, regions; macros |
| `ansi_parser`, fuzz `ansi_parser` | terminal parsing |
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
| `os-boundary`, `galloc` | the two repository rules, as tests |
