# Narval subsystems, one by one

Deep dives that [ARCHITECTURE.md](ARCHITECTURE.md) only summarises. Each section says what the
subsystem owns, how data moves through it, the invariants that bite, and the tests that cover it.

1. [Buffers and editing](#1-buffers-and-editing)
2. [Panes and the screen layout](#2-panes-and-the-screen-layout)
3. [Terminal panes](#3-terminal-panes)
4. [Language servers (LSP)](#4-language-servers-lsp)
5. [The debugger (DAP)](#5-the-debugger-dap)
6. [Projects](#6-projects)
7. [Packages](#7-packages)
8. [Daemon mode](#8-daemon-mode)
9. [narval-gui](#9-narval-gui)
10. [Popups, prompts, status bar, which-key](#10-popups-prompts-status-bar-which-key)
11. [Memory, logging and diagnostics of narval itself](#11-memory-logging-and-diagnostics-of-narval-itself)

---

## 1. Buffers and editing

**Files:** `src/buffer/buffer.c` (lifecycle, rows, characters) with `buffer_undo.c`, `buffer_edit.c`, `buffer_find.c`,
`buffer_git.c`, `buffer_lsp.c` (the rest of the module; `src/buffer/buffer_internal.h` is what they share),
`src/buffer/buffer.h`, `src/core/file_io.c`, `src/core/editor_op.c`, `src/base/utf8.c`, `src/base/text_rows.c`, `src/builtins/builtins_edit.c`,
`src/core/autosave.c`, `src/buffer/replace.c`, `src/core/macro.c`.

* `bufferCreate(path, state, type)` allocates a `Buffer`, links it into the ring after `E.buffers`, and
  for a file: `bufferMaybeStartLsp` (before reading), `editorOpen` (read it), `bufferMaybeSyncLsp`
  (after reading), `bufferRefreshGitInfo`, then fires the `buffer-opened` hook. For a terminal buffer it
  spawns the shell (`ptySessionSpawn`).
* `bufferClose` asks first for a modified file or a live terminal, refuses to kill the last buffer, fires
  `buffer-killed`. A buffer's `prompt_holds` (daemon mode) can block killing it.
* **Every text mutation funnels through a few primitives** (`bufferRowInsertChar`, `bufferRowDelChar`,
  `bufferInsertRow`, `bufferInsertText`, `bufferDeleteRegion`, `bufferApplyTextEdit`). They are what
  record undo entries, bump `dirty` and `edit_seq`, move breakpoints (`breakpointsLinesInserted/Removed`),
  shift the other panes' cursors (`splitScreenLinesShifted`) and the folds (`foldLinesShifted`), and invalidate the highlighter cache. If you
  edit `Row`s directly you will skip all of that.
* **Folds** (`fold.c`) are found from the indentation, not from the language server, so every language has them.
  A buffer keeps its collapsed ranges; a row hidden by one takes no screen row, so **a screen row is not
  `file row - y_offset`**: use `foldVisibleBetween` / `foldVisibleOffset` / `foldViewBottom`, which are that
  arithmetic when nothing is folded. `editorScroll()` opens the folds around a cursor that landed on a hidden
  row, so a jump, a search or an undo needs no fold code. Folds aren't saved, and reloading the file opens them.
* **Undo** (`UndoEntry` kinds: insert/delete char, split/join line, insert row, insert/delete text).
  Entries are self-inverting; `group_id` ties entries into one user-visible step;
  `bufferUndoGroupBegin/End` make a multi-edit command one step (query-replace, LSP rename).
* **Two change counters:** `dirty` (reset on save) and `edit_seq` (never reset). The LSP document version
  is derived from `edit_seq`, because a server that sees the version go backwards after a save drops edits.
* **Saving** writes `<file>.narval-save` and renames it over the file (`os_replace_file`), so a failed write
  leaves the old file intact. CRLF files keep CRLF (`buf->crlf`).
* **Disk changes:** `fileCheckDiskChanges()` runs from `editorTick`; an unmodified buffer reloads,
  a modified one asks (`disk_conflict`).
* **Autosave:** copies of modified buffers go to `~/.narval/autosave/` every `AUTOSAVE-INTERVAL` seconds;
  opening the file afterwards offers recovery.
* **Characters, not bytes:** see [ARCHITECTURE §4](ARCHITECTURE.md#4-the-global-state-editorconfig-e).
  Use the helpers in `utf8.h` (`utf8CharWidth`, `utf8ColumnOf`, `utf8IndexAtColumn`, `utf8IsPrintable`).
* **Git gutter:** `bufferRefreshGitInfo` shells out to `git` on open and after save, never per frame
  (it would be far too slow at a 50 ms tick).
* **Keyboard macros** hook `editorReadKey`, the one place every key passes, so keys typed into prompts
  while recording replay as well.

**Tests:** `test_buffer.c` (edits, undo/redo, regions, text edits), `test_utf8.c`, `test_macro.c`,
`test_keys.c`; `smoke` (types, saves, quits in a pty).

---

## 2. Panes and the screen layout

**Files:** `src/ui/split_screen.c` (the module with the most references to `E`), `src/core/output.c`.

* `E.layout.panes[]` is a flat array of `EditorPane {buffer_id, width, height, origin_x/y, cursor_x/y,
  x_offset/y_offset, saved_*, id}` plus `active_pane`. A divider column or row sits between neighbours.
* `splitScreenSplitActive(SPLIT_VERTICAL | SPLIT_HORIZONTAL)` subdivides the active pane; there is no depth
  limit. `splitScreenClosePane` hands the freed space to the neighbours on one side.
* **Cursor ownership:** `buf->x/y` is the cursor of the pane that has focus; other panes keep theirs in
  `saved_x/y` for `saved_buffer_id`. `splitScreenSyncCursor()` runs before every key and every redraw to
  notice that focus (or the shown buffer) changed. `paneFitShownBuffer()` in `output.c` refits the scroll
  when a pane shows a different buffer than last frame.
* Anything that changes pane geometry must call `splitScreenSyncTerminalSizes()` so terminal panes' ptys
  learn their new size.
* The explorer sidebar is `splitScreenWithSidebar` (fixed-width left pane).
* Mouse: `splitScreenPaneAt(row, col)` maps a screen cell to a pane; `editorMouseFocusPane`,
  `editorMouseSetCursor` in `input.c`.

**Tests:** pty tests `pane-cursors`, `close-panes`, `mouse-split-panes`.

---

## 3. Terminal panes

**Files:** `src/process/pty_session.c`, `src/term/ansi_parser.c`, `src/term/term_render.c`, `src/os/os.h` (`OsPty`).
The parser does not know `Buffer`: it draws on a `TermScreen` (`src/term/term_types.h`), pointers to the rows,
their count, the parser state and the cursor and mark rows, which a terminal buffer lends with
`bufferTermScreen()` and which `narval-gui` fills from its own grid.

```mermaid
flowchart LR
  shell["shell or program<br/>on a pty"] -->|bytes| os["os_stream_read"]
  os --> feed["ansiParserFeed(buffer, bytes)"]
  feed --> rows["TERMINAL_BUFF rows<br/>Utf8Char + TermCellAttr"]
  rows --> render["termRenderRow<br/>rows back to SGR text"]
  render --> frame["editorDrawPane frame"]
  key["key in a terminal pane"] --> fwd["ptyForwardKey<br/>keyEscapeSequence"] --> shell
```

* `ptySessionSpawn` opens a pty (`os_pty_open`: forkpty on Unix, ConPTY on Windows) in the project's root
  (`projectRootOrCwd`). `ptySessionSetNextProgram` runs a specific program instead of the shell
  (used by `terminal-run`, the LSP installer, the debugger's `runInTerminal`).
* The parser (`TermParserState`) handles CSI/OSC/ESC, SGR (16, 256 and truecolour), cursor moves, scroll
  regions (DECSTBM), the alternate screen (vim, less, htop), insert/delete line, wide and combining
  characters, and a pending-wrap flag like xterm. Rows below `screen_top_row` are the screen; those above
  are scrollback, trimmed to `TERMINAL-SCROLLBACK` rows (`rows_dropped` lets panes keep their place).
* **The GUI reuses this parser** to turn the editor's own frames into its cell grid.
* The parser reads bytes nobody controls, so it is **fuzzed** (`fuzz_ansi_parser`); a crash found by the
  fuzzer goes into `test/fuzz/corpus/ansi_parser/` as a regression.

**Tests:** `test_ansi_parser.c`, `fuzz-corpus-ansi_parser`, pty tests `less-*`, `vim-*`, colours, wide
characters, burst typing.

---

## 4. Language servers (LSP)

**Files:** the client is four files, `src/lsp/lsp_client.c` (server process, `initialize`, framing, dispatch of
what the server sends, diagnostics, debounces), `src/lsp/lsp_sync.c` (didOpen/didChange/didClose, positions, URIs),
`src/lsp/lsp_requests.c` (completion, definition, references, hover, signature help, rename, code actions,
formatting, applying edits) and `src/lsp/lsp_symbols.c` (symbols, inlay hints, macro expansion, struct layout,
call hierarchy); `src/lsp/lsp_internal.h` is what they share and `src/lsp/completion.h` (the name it had when
it was one file) is the public API. Also `src/lsp/lsp_ui.c` (popups, diagnostics, symbol helpers),
`src/lsp/lsp_install.c`, `src/base/jsonrpc_stream.c`, `src/base/cJSON.c`, `src/lsp/buffer_lsp.c` (which server a buffer
belongs to, per-buffer sync), `src/core/output.c` (gutter/inline marks).

**Objects**

* `struct lspServerConfig_t` (`E.lsp_servers[]`): one `(lsp-server "ext" "language-id" "cmd" args...)` entry.
* `LspClient` (`E.lsp_clients[]`, at most `LSP_MAX_CLIENTS` = 8): one per **server command**, created the
  first time a matching file opens. Holds the process (`OsProc`), the framing state, a state machine
  (`LSP_NOT_STARTED` → `INITIALIZING` → `READY` → `SHUTTING_DOWN` → `SHUTDOWN`), up to 64 pending requests
  (`LspPending {id, callback}`), debounce timers, and what the server said in `initialize` (trigger
  characters, incremental sync, UTF-8 vs UTF-16 positions, inlay hint support).
* A buffer finds its client with `lspClientForBuffer()`; it is the one whose command its file extension's
  `lsp-server` entry names.

**Lifecycle of a server**

```mermaid
sequenceDiagram
  autonumber
  participant B as bufferCreate
  participant S as bufferMaybeStartLsp
  participant I as lsp_install.c
  participant C as lsp_client.c
  participant X as language server

  B->>S: a file opened
  S->>S: lspServerConfigFor(extension)? one client per command
  S->>S: projectLspRoot: known root, declined, or ask
  S->>I: lspInstallOffer: is the program on PATH?
  I-->>S: no, offered an install in *lsp-install* (a later tick asks again)
  S->>C: lspStart(root, argv)
  C->>X: os_proc_spawn, then initialize
  X-->>C: capabilities (lspPoll reads, lspFeed frames)
  C->>X: initialized, didOpen for each open buffer of its language
  Note over C,X: from now on, edits flow through the debounces below
  C->>X: didChange (debounced), completion, hover, definition, ...
  X-->>C: responses (pending callback by id) and notifications (publishDiagnostics)
  C->>C: runHooks("lsp-ready")
```

**Data flow in the run loop**

1. `editorWatchStreams` adds each server's stdout to the wait; `editorHandleStreams` calls `lspPoll`.
2. `lspPoll` → `lspFeed` → `jsonRpcStreamFeed` (Content-Length framing, shared with the DAP client) →
   `lspHandleMessage`: a response runs its `LspPending` callback; a notification (diagnostics) updates
   `E.lsp_diagnostics`; a server request is answered.
3. Writes to the server are **queued** (`os_proc_write` may not take everything) and flushed by
   `lspFlushWrites()` every tick; a server that takes nothing for `LSP_WRITE_STALL_MS` (10 s) is stopped.
4. **Debounces** (`define.h`): completion 120 ms after the last word/trigger keystroke
   (`lspScheduleCompletion`, `lspCompletionDebounceTick`); document sync 250 ms after *any* edit
   (`lspSyncDebounceTick` compares `edit_seq` with `lsp_synced_seq`); symbols and inlay hints once the
   server has caught up (`lspDecorationsTick`).
   Document highlights and semantic tokens (`src/lsp/lsp_highlight.c`) follow the same rule from
   `lspHighlightTick`: tokens per shown buffer after each synced edit (a range around the view for a server
   that only answers ranges or a file past 20 000 rows), highlights once the cursor has rested 150 ms on a word.
   An answer is kept only if `edit_seq` still equals the one it was asked at; the tokens carry the hash of their
   text, so until the next answer each is drawn only where its text still is. `editorDrawPane` applies
   `lspHighlightApplyOverlay` to the row after selection and inlay hints; columns go through
   `lspUnitsToIndex`/`lspIndexToUnits` (UTF-8 bytes or UTF-16 units, as the server agreed).
5. Completion responses go through `lspParseCompletion`, which filters and ranks against the typed prefix
   into `E.lsp_completion`; `lsp_ui.c` draws the popup.

**Invariants and traps**

* Positions: LSP columns are UTF-16 code units unless the server agreed to UTF-8 (`utf8_positions`).
  Converting to and from `Utf8Char` indices is where off-by-one bugs live.
* Versions must only go up (`lspDocumentVersion` from `edit_seq`).
* Incremental sync sends only the changed range, computed against `lsp_sent_text`.
* Blocking waits exist for a few things (`lspAwaitResponse`, up to 2 s, used by document symbols from Lisp);
  do not add more.
* A server that refuses `initialize` leaves `start_error`, and is retried at the next file of its language.
* The first time a server would start in a project, narval asks: "Start the clangd language server for
  this project? (y/n)" and then for its root. The answer is remembered per project in
  `~/.narval/lsp-roots` (a "no" too), so it isn't asked again; the project's `LSP-ROOT` setting
  (`#f` for never) decides without asking.
* **Compile commands** (`src/lsp/lsp_compile.c`): a project's `COMPILE-FLAGS` and `COMPILE-COMMANDS` become one
  command per file, sent to clangd with `workspace/didChangeConfiguration` (its `compilationDatabaseChanges`
  extension): the opened file's before its `didOpen`, the others' a few per tick. Looked at again every second,
  so a reloaded config or a new `cmake` run applies by itself. Why not the alternatives: a generated `.clangd` or
  `compile_commands.json` puts a file in the project, and `--compile-commands-dir` or `fallbackFlags` hold for the
  whole server, while one clangd serves every project. The cost is that a command sent hides the one clangd would
  have found, so narval reads `compile_commands.json` itself to add flags to it. clangd can't unlearn a command
  either: once some were sent, a project keeps getting them, without the flags when those are removed.
  A cross gcc is asked for its include directories (`gcc -E -v -`, once per set of `-m` flags), only in a trusted
  project since the database names the program, and options only gcc has are left out (`isGccOnly`).

**Tests:** `test_lsp_symbols.c`, `test_lsp_completion.c`, `test_lsp_start.c`, `test_lsp_install.c`,
`test_completion.c` (prompt TAB completion, a different thing), `fuzz_lsp` (frames, JSON, edits to an
open buffer), `test_lsp_compile.c`, pty tests `lsp-install`, `compile-flags-sent`, `compile-flags-cross`. They feed raw JSON through
`lspFeed` or use `tools/fake_lsp_server.py`; only `compile-flags-clangd` runs a real server (skipped without clangd).

---

## 5. The debugger (DAP)

**Files:** `src/dap/dap.c` (client and sessions), `src/dap/breakpoints.c` (the store), `src/dap/debug_ui.c`
(panel, gutter, inline values), `src/builtins/builtins_debug.c` (Lisp API), `packages/c`, `packages/python`,
`packages/stm32` (adapter registration), `tools/pty_tests.py` (end-to-end).

* **Adapters** are registered from Lisp, like language servers: `(dap-adapter "c" "gdb" "-i" "dap")`.
  Launch arguments are handed to the adapter as JSON, so narval knows nothing adapter-specific except a
  few gdb quirks (`gdbArgv`) and the order of `launch` / `configurationDone` (see the long comment at the
  top of `dap.c`).
* **One session per project** (up to `DAP_MAX_SESSIONS` = 8). The panel and the commands act on the
  current project's session. In a daemon, a session reports to the window that started it
  (`dapSetWindowHooks`).
* **State:** `DAP_OFF`, `STARTING`, `RUNNING`, `STOPPED`. On a `stopped` event the client asks for the
  stack, the selected frame's scopes and variables; each answer refreshes the panel. Every such request
  carries a **generation** (`s->gen`) so a late answer for state that is gone is dropped instead of
  landing in freed memory.
* **Breakpoints** are one editor-wide list keyed by file path, not by buffer or session
  (`breakpoints.c`), so they can be set before any session, survive closing the buffer, and are
  re-sent to every new session. They **follow edits** to open buffers. `breakpointsSetListener` is how
  `dap.c` is told something changed, which avoids `breakpoints.c` depending on the client. The list
  is saved to a file and restored (`breakpointsSave/Load`).
* **UI:** the `*debug*` panel and `*debug-output*` are read-only scratch buffers re-rendered from `dap.c`'s
  state on change (`debugUiRefresh`); gutter marks and the stopped line's background are drawn by
  `editorDrawPane` through `debugUiDrawGutter` / `debugUiIsCurrentLine`; inline variable values by
  `debugUiDrawInlineValues`.
* **Transport:** stdio, or TCP (`os_tcp_connect`) for adapters that listen on a port; framing shared with LSP
  (`jsonrpc_stream.c`).
* Keys live under the `debug` prefix (`CTRL-x B`), and `debug-view` inside the panel
  (see wiki `Debugger.md`).

**Tests:** `test_dap.c`, `test_breakpoints.c` (unit, feed messages with `dapFeed`); pty tests against
real gdb, lldb-dap and debugpy (`debugger-gdb`, `-attach`, `-lldb`, `-python-in-terminal`, `-over-tcp`,
`-logpoints`, `-exceptions`, `-watches`). These skip when the debugger isn't installed.

---

## 6. Projects

**Files:** `src/project/project.c`, `src/project/project.h`, `src/project/project_search.c`, `src/base/project_files.c`,
`src/ui/file_finder.c`, `packages/dashboard`, `packages/compile`.

* A project is the **nearest directory above a file** that holds a marker: `.narval`, `.beluga` (legacy),
  `.git`, `compile_commands.json`, plus `(project-add-marker ...)`.
* `E.projects[]` is remembered in `~/.narval/projects` (most recent first, max 100). `E.current_project`
  follows the active pane: `projectSyncActive()` runs every tick; `projectActivateForBuffer()` also runs
  **before a file is read**, so it loads with its project's settings.
* A project may have `<root>/.narval/init.lisp`. It runs only when the project is **trusted**
  (`project-trust`), in an environment that extends the global one (`Project.config_env`), and its
  settings are copied into `Project.constantes`. While the project is current, `E.constantes` is that copy.
* **Sessions** (`session.c`): with `SESSION-RESTORE #t` (off in the shipped config), started in a project without a file, narval reopens its files, cursors and
  panes from `~/.narval/sessions/`; `project-switch` does too, saving the one it leaves. One project is
  followed at a time, saved every 5 s if it changed and on exit. Not in the daemon, nor for `narval file`.
* Services keyed by project: LSP root (`projectLspRoot`, `LSP-ROOT` setting), compile commands, the debugger session,
  terminal start directory, find-file / grep root, the dashboard.
* Project search runs `git grep` (or searches the files itself outside a repository), file finding
  `git ls-files` (or the walker), into a read-only `*search*` buffer whose `focus_prefix` is `search`. The
  prompt's search and `project-search-word` run in the background (`projectSearchTick()`); results that come
  after the user went on don't take the pane. `project-search "text"`, `project-grep` and project-wide
  replace wait (5 s at most). Replace only gets the exact text in tracked files.
* The word index (`word_index.c`) reads each project once, in the background, 8 ms per tick, and keeps the
  last four projects. Files over 1 MB and words past 400,000 are left out; a save adds the file's new words,
  a change from outside (a `git pull`) is only seen at the next start.

**Tests:** `test_project_grep.c`, `test_settings.c`, `test_session.c`; pty tests `session-*`, `project-root-start`, `project-config`,
`dashboard*`, `project-switch`.

---

## 7. Packages

**Files:** `src/project/packages.c`, `packages/<name>/{package.lisp,init.lisp}`, `packages/package/init.lisp`
(the manager), `test/test_packages.c`, `test/test_packages.sh`.

* `(add-package "name" ["dir"])` → `loadPackage`: finds the directory (a package in `~/.narval/packages`
  wins over the bundled copy in the installed data dir), reads `package.lisp`
  (`(define-package "name" (description "...") (version ..) (requires ..))`), loads its requirements,
  then `configLoadFile`s `init.lisp` form by form. It runs **once per session**; a state table
  (`LOADING`/`LOADED`/`FAILED`) stops cycles.
* C only does load order, versions (`packageVersionCompare`) and per-package state. **Installing,
  updating, locking and removing is Lisp** in `packages/package/init.lisp`: `use-package`, a lockfile
  of exact commits (`personal-config/packages.lock`), `CTRL-x c l`. `narval --sync-packages` is the
  headless entry for a new machine.
* Bundled packages: `package`, `smart_delimiters`, `outline`, `explorer`, `dired`, `git`, `dashboard`, `compile`,
  `themes` + six themes (`theme-dark|light|nord|gruvbox|dracula|solarized-light`), and the language
  packages `c`, `python`, `rust`, `php`, `latex`, `yaml`, `nodejs`, `angular`, `lisp`, `markdown`, `stm32`.
* A language package registers: `lsp-server`, `lsp-server-install`, `dap-adapter`,
  `syntax-define-language` / `syntax-add-keyword` / `syntax-add-type` / `syntax-add-span`, and a
  `map-key "CTRL-d" ... "no-prefix" "ext"` comment toggle scoped to its extensions.
* `install.sh --dev` symlinks `~/.narval/packages/*` to the checkout so edits apply after a restart.

---

## 8. Daemon mode

**Files:** `src/daemon/daemon.c` (902 lines), `src/daemon/daemon_client.c`, `src/daemon/daemon_frame.c`,
`src/daemon/daemon_frame.h`, `src/os/os.h` (`OsServer`, `OsConn`).

```mermaid
flowchart LR
  subgraph proc["narval --daemon (one process)"]
    shared["shared: buffers, Lisp, LSP clients,<br/>terminal panes, background processes"]
    v1["ClientView 1<br/>layout, prefix, popups,<br/>status message, last frame"]
    v2["ClientView 2"]
    E["global E"]
    shared --- E
    v1 -. "viewLoad / viewSave" .-> E
    v2 -. "viewLoad / viewSave" .-> E
  end
  c1["narval -c (terminal 1)"] <-->|"frames H I R / O X"| v1
  c2["narval -c (terminal 2)"] <-->|"frames"| v2
```

* The wire protocol is a type byte + 4-byte length + payload: `H` hello (size, cwd, files), `I` input,
  `R` resize (client → daemon), `O` output, `X` exit (daemon → client), `K` kill.
* **The trick:** the editor reads window-specific state from the global `E`, so rather than thread a client
  through every function, the daemon **swaps a window's `ClientView` into `E`** before acting for it
  (`clientSwitchTo`), and saves it back after. One window is current at a time, and the daemon's
  `ScreenDriver` sends drawing and key reads to that one.
* Each 50 ms tick: accept clients, read what they sent, handle each window's keys with that window current,
  draw every window. An edit in one window shows in the others on the next tick.
* Prompts (`editorPrompt`) are nested loops; while one waits, `serveOtherWindows` runs the other windows
  from inside it. They nest on one stack, which is a known limitation (see `TODO.md`).
* Anything holding a Lisp value per window (the list popup) must be reported to the GC
  (`daemonVisitLispRoots`).
* **If you add per-window state to `E`, you must add it to `ClientView` and `viewSave/viewLoad/viewFree`**,
  or windows will leak state into each other.

**Tests:** `test_daemon_frame.c`; pty tests `daemon-*` (start, client auto-start, per-window cwd,
concurrent prompts, force-kill).

---

## 9. narval-gui

**Files:** `src/gui/gui_sdl.c` (window, events, grid drawing), `src/gui/gui_draw.c` (box and block
characters), `src/gui/gui_font.c` (font faces: a family's own bold and italic), `src/os/os_window.c`
(title bar colour), `src/gui/gui.h`, `test/test_gui.c`.

* `guiOpen()` creates the window and installs a `ScreenDriver`; `guiConfigure()` applies `GUI-FONT` /
  `GUI-FONT-SIZE` (called once after `initEditor`, and again after every `config-reload` through
  `editorSetConfigReloadListener`).
* **Output:** frames from `editorRefreshScreen` are fed to `ansiParserFeed` into a cell grid; the grid is
  drawn when the run loop next waits, one cached glyph texture per codepoint and style, tinted per
  cell; HiDPI is handled with density scaling; fallback fonts for emoji and CJK.
* **Input:** SDL key events become xterm byte sequences (`guiKeyBytes`, `specialKey`), pushed on a queue
  that `read_keys` drains; SDL text input is used for layouts, dead keys and AltGr; clicks and wheel become
  SGR mouse reports. Result: the editor's key reader is unchanged.
* **Memory:** SDL's allocator is replaced with galloc's (`sdlMalloc`...), which is why galloc has a lock.
* Tests run with `SDL_VIDEO_DRIVER=dummy` (not `offscreen`: macOS has no EGL for it).

---

## 10. Popups, prompts, status bar, which-key

| thing | file | shape |
|---|---|---|
| Shared popup look | `popup_ui.c` | `popupStyleInit()` derives colours from the theme at every draw, so theme changes show on the next frame |
| Generic Lisp picker | `list_popup.c` | `(editor-list-popup title items on-select on-cancel filterable?)`; single global instance; callbacks are GC roots |
| Buffer switcher | `buffer_switcher.c` | walks the buffer ring live, no snapshot |
| Find file | `file_finder.c` | snapshots the project's files into a flat `char*` array so each keystroke is a plain C scan |
| LSP completion / hover | `lsp_ui.c` | `E.lsp_completion`, `E.lsp_info` |
| Prompts | `input.c` (`editorPrompt`, `editorPromptEx`) | a nested read loop, with TAB path completion (`fileCompletionMatches`); M-x is a prompt with `prompt_is_command` |
| Status bar | `status_bar.c` | segments you can reorder or add from Lisp (`status-bar-segments`, `status-bar-add-segment`) |
| Which-key | `which_key.c` | after a short pause on a pending prefix, lists what you can press; at M-x lists matches |

All of these draw **into the frame's `abuf`** and are modal in the order listed in
[ARCHITECTURE §5.3](ARCHITECTURE.md#53-a-key-press). A new modal popup needs both a draw call in
`editorRefreshScreen` and a key hook in `editorProcessKeypress`, and its state (and any Lisp values)
needs to be daemon-aware and GC-aware.

---

## 11. Memory, logging and diagnostics of narval itself

* **galloc** (`gutils.c`, `galloc.h`; base layer): macros record `__FILE__`, `__LINE__`, `__func__` for every block in a
  hash-indexed list. `gReportMemory` prints blocks by site. `gadopt/gforget` list memory obtained another
  way (mmap, the Lisp heap pages). Debug builds (`-DAPP_DEBUG`) write `~/.narval/memory-at-exit.log`
  and enable the **memory inspector** (`CTRL-x m`, `memory_inspector.c`): per-site view, baseline diff,
  ENTER opens the allocating line, and the process's own memory from the OS (`os_heap_in_use`).
* **Debug log** (`debug_log.c`, base layer): `logError/logWarn/logInfo` and `appDebug` write to two in-memory
  rings (2000 entries each) so a chatty server can't push the startup out; shown by `CTRL-x h l`
  (`*debug-log*`, built by `debug_view.c`). `-DAPP_DEBUG` also writes `~/.narval/debug.log`.
* **Config errors** (`config_load.c`): recorded with file and line, shown in `*config-errors*`.
* **Lisp log** `~/.narval/lisp_log.err` is where the interpreter writes its error text, read back by
  `config_load.c` to put the reason in the message.
