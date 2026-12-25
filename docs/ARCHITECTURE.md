# Narval architecture

How the editor is put together, from the top: what runs, what owns what, and
how a key press becomes pixels. Read this first; [SUBSYSTEMS.md](SUBSYSTEMS.md)
goes deeper on LSP, the debugger, the daemon and the rest, and
[SOURCE-MAP.md](SOURCE-MAP.md) says what every file is for.

Everything here was read from the code at commit `38ac627` (version 4.2.0, branch
`develop`). Function names are given so you can grep for them; line numbers are
not, because they drift.

---

## 1. The mental model in six sentences

1. Narval is **one single-threaded process** with **one global state struct**, `EditorConfig E`
   (`src/core/data.h`, defined in `main.c`). Almost everything reads and writes it. The types it holds are
   in the `*_types.h` headers (`base/text_types.h`, `buffer/buffer_types.h`, `lsp/lsp_types.h`, ...), which a file that only
   needs a type can include on its own.
2. A **buffer** is a row of `Utf8Char`s. Buffers live in a circular doubly linked ring (`E.buffers`);
   **panes** are rectangles on screen, each showing one buffer (`E.layout.panes`).
3. The editor draws **ANSI text frames** and reads **xterm key bytes**, always through a `ScreenDriver`.
   The terminal, a daemon client window and the SDL window are three implementations of the same driver,
   so every feature works in all of them.
4. **The editor core is C, but behaviour is Lisp.** Commands are C functions registered as Lisp builtins;
   key bindings, hooks, settings, language support and whole features (git, dired, dashboard, the package manager)
   are Lisp in `config/init.lisp` and `packages/*/init.lisp`.
5. Everything the OS provides goes through **`src/os/os.h`**, implemented twice
   (`src/os/os_posix.c`, `src/os/os_win32.c`). Nothing else may include an OS header.
6. Everything is allocated with **`galloc`**, which records where each block came from.

---

## 2. The big picture

```mermaid
flowchart TB
  entry["main.c starts one of four modes<br/>narval · narval-gui · narval --daemon · narval -c"]
  loop["Run loop (editor_op.c; the daemon has its own)<br/>wait 50 ms · read streams · handle a key · tick · draw"]
  entry --> loop

  subgraph input["Input"]
    direction LR
    kr["readUtf8Char (key_reader.c)<br/>xterm bytes become a key"] --> kp["editorProcessKeypress<br/>popups first, then key bindings"]
  end

  subgraph brain["Behaviour"]
    direction LR
    lisp["Lisp interpreter<br/>init.lisp and packages<br/>call C builtins"] --> state["EditorConfig E<br/>buffers · panes · bindings<br/>settings · theme · projects"]
  end

  subgraph feat["Features that also read streams"]
    direction LR
    f1["LSP client<br/>lsp_client.c · lsp_ui.c"]
    f2["Debugger<br/>dap.c · debug_ui.c"]
    f3["Terminal panes<br/>pty_session.c · ansi_parser.c"]
    f4["Projects, search,<br/>packages, daemon"]
  end

  subgraph output["Output"]
    direction LR
    draw["editorRefreshScreen<br/>builds an ANSI frame"] --> diff["screenDiffWrite<br/>only changed rows"] --> drv["ScreenDriver"]
  end

  subgraph drivers["Three screens"]
    direction LR
    d1["terminal"]
    d2["daemon client window"]
    d3["SDL window"]
  end

  osl["OS layer: src/os/os.h<br/>os_posix.c or os_win32.c"]

  loop --> input
  loop --> feat
  kp --> lisp
  feat --> state
  state --> draw
  drv --> drivers
  drivers --> osl
  feat --> osl
```

The two things that make the design easy to hold in your head:

* **One tick, one thread.** Nothing runs concurrently with the editor (language servers, debug adapters
  and shells are separate *processes* that the loop reads with non-blocking I/O). There are no locks in
  the editor itself, except galloc's, because SDL's allocations can come from SDL's own threads.
* **Lisp is not a plugin layer bolted on the side, it is the control plane.** A key press looks up a Lisp
  value in `E.key_binds` and evaluates it. Most of what you see (`CTRL-x g` git status, `CTRL-x D` dashboard)
  is a package calling C builtins.

---

## 3. What gets built

`meson.build` produces these targets:

| target | sources | notes |
|---|---|---|
| `narval-os-posix` / `narval-os-win32` | `src/os/os_posix.c` / `os_win32.c` | static lib, exactly one per platform |
| `narval-base` | `src/base/*.c` (`gutils.c`, `utils.c`, `utf8.c`, `cJSON.c`, `jsonrpc_stream.c`, `subprocess.c`, `debug_log.c`, ...) | static lib: allocation, strings, JSON, subprocesses, the log; no editor |
| `narval-lisp` | `src/lisp/lisp_impl.c` | static lib: the interpreter |
| `narval-term` | `src/term/*.c` (`screen_driver.c`, `ansi_parser.c`, `term_render.c`, `screen_diff.c`) | static lib: the terminal, on rows of text |
| `narval-core` | the other folders of `src/` (`core`, `buffer`, `ui`, `builtins`, `lsp`, `dap`, `project`, `process`, `daemon`, `diagnostics`) | static lib; **the editor, everything but `main()`**, so tests link it (it links the libraries above) |
| `narval` | `main.c` + `narval-core` + OS lib | the terminal editor |
| `narval-os-window`, `narval-gui` (lib) | `src/os/os_window.c`; `src/gui/*.c` | only if SDL3 + SDL3_ttf are found (`-Dgui=`) |
| `narval-gui` (exe) | `main.c` with `-DNARVAL_GUI` + GUI libs | the same editor in a window |
| `test_*` | `test/test_*.c` + `test/test.c` | one executable per unit test, linked with `narval-core` |
| `layer_base`, `layer_lisp`, `layer_term` | `test/layer_link.c` | each library linked by itself with the ones below it: proof that it takes nothing from above (tests `link-*`) |
| `fuzz_ansi_parser`, `fuzz_lsp` | `test/fuzz/*` | corpus replay by default, libFuzzer with `-Dfuzzers=true` |

Compile rules that shape the code (see [CONVENTIONS.md](CONVENTIONS.md)): the core is plain C99
(`c_std=c99`), compiled with `-Werror=implicit-function-declaration` and no feature-test macros,
`-Wdeclaration-after-statement`, and `-DLISP_NO_MMAP`. The interpreter's implementation is compiled once,
in `src/lisp/lisp_impl.c`, its own library (`narval-lisp`), so that the vendored code does not have to follow the
`-Wdeclaration-after-statement` rule.

The libraries are layered: `narval-os` < `narval-base` < (`narval-lisp`, `narval-term`) < `narval-core`. A
library may include only the headers of its own folder and of the folders below it, and may not use `E`
(`tools/check_layers.sh`, strict in `meson test`); the `link-*` tests prove the same at link time. Each library is
a folder of `src/` (`os/`, `base/`, `lisp/`, `term/`); the editor's folders are listed in
[SOURCE-MAP](SOURCE-MAP.md#the-folders-and-the-libraries).

---

## 4. The global state: `EditorConfig E`

Defined in `src/core/data.h` (which holds only this struct). Field groups worth knowing:

| group | fields | owner module |
|---|---|---|
| Screen | `screenrows` (**terminal rows minus 2**: status bar and message bar), `screencols`, `layout` | `output.c`, `split_screen.c` |
| Buffers | `buffers` (ring head), `number_of_buffer` | `buffer.c` |
| Input dispatch | `key_binds[]`, `prefix[]`, `prefix_state`, `hooks[]` | `builtins_core.c` (`mapKey`, `addHook`), `input.c` |
| Lisp | `ctx` (the interpreter), `ctx_data`, `init_file_path` | `init.c`, `config_load.c` |
| Settings | `constantes` (current project's), `global_constantes` | `settings.c` |
| Theme | `theme` (ANSI strings per role) | `builtins_syntax.c` (`editor-set-theme-color`) |
| LSP | `lsp_clients[]`, `lsp_servers[]`, `lsp_completion`, `lsp_diagnostics`, `lsp_info` | `lsp_client.c`, `lsp_ui.c` |
| Syntax | `languages[]` | `syntax_highlighter.c`, `builtins_syntax.c` |
| Popups | `buffer_switcher`, `list_popup`, `file_finder`, prompt fields | their own `.c` |
| Projects | `projects[]`, `current_project` | `project.c` |
| Run state | `exit_requested`, `initialized`, `batch`, `cwd`, `mouse_row/col`, `status_msg` | various |

A `Buffer` (`struct buffer_t`) carries far more than text. In addition to `row[]/numrows` it holds the
cursor (`x`, `y`), the mark, undo/redo stacks, the pty and terminal parser state for terminal buffers,
git info for the gutter, LSP sync bookkeeping (`edit_seq`, `lsp_synced_seq`, `lsp_sent_text`), LSP
decorations (symbols, inlay hints), the syntax highlighter's block-comment cache, disk-state for
change detection, buffer-local Lisp values (`locals`), and its project index.

Three buffer types (`enum buffer_type`):

* `FILE_BUFF`: a file (or a generated read-write buffer).
* `TERMINAL_BUFF`: rows are a parsed terminal screen, with per-cell colour in `Row.attrs`.
* `EXPLORER_BUFF`: despite the name, **any read-only scratch buffer whose rows Lisp or C sets**:
  `*search*`, `*debug*`, `*help*`, `*packages*`, `*memory*`, the dashboard, dired, the explorer sidebar.
  `buffer.focus_prefix` names the keymap that becomes active when it gets focus.

A `Row` is `Utf8Char* characters` (one entry per **character**, up to 4 bytes + a length) plus
`attrs` for terminal rows. So `buf->x` is a **character index**, not a byte offset and not a screen
column: wide characters take two columns (`utf8ColumnOf`, `utf8IndexAtColumn` convert).
A tab of the file is one character that takes the columns up to the next `TAB-LENGTH` stop; it becomes
spaces only as the row is printed (`expandRenderedTabs` in `output.c`), so saving writes it back. A NUL
byte is held as `UTF8_NUL`, since rows end at a real one, and control characters are drawn as pictures.

Panes are a **flat array of rectangles**, not a tree. Each split subdivides the active pane
(`splitScreenSplitActive`), and each pane keeps its own cursor and scroll for its buffer
(`saved_x/saved_y`, swapped by `splitScreenSyncCursor`).

---

## 5. Life of a process

### 5.1 Startup (`main.c`)

```mermaid
sequenceDiagram
  autonumber
  participant M as main()
  participant I as initEditor (init.c)
  participant L as Lisp interpreter
  participant C as config_load.c
  participant P as packages.c
  participant R as run loop

  M->>M: parse args: --daemon, -c, --kill, --sync-packages, files
  M->>M: os_init, then guiOpen (GUI) or enableRawMode (terminal)
  M->>I: initEditor()
  I->>I: splitScreenInit, seedUserDir (first run copies default config to ~/.narval)
  I->>L: lisp_init, lisp_lib_load, lispGcInit
  I->>L: initBuiltins: registerBuiltin for ~200 C functions
  I->>C: configSnapshotEnv (what a reload restores)
  I->>C: configLoadFile(~/.narval/config/init.lisp)
  C->>L: eval form by form, errors recorded with file:line
  L->>P: (add-package "x") for each package
  P->>C: configLoadFile(packages/x/init.lisp)
  I->>I: settingsLoad, projectInit, initBreakpointStore
  M->>M: open splash buffer, then the file arguments
  M->>L: runHooks("after-init")
  M->>R: while not exit_requested: editorRunLoop()
```

Facts to keep in mind:

* A mistake in `init.lisp` **does not stop the editor**. Each top-level form is evaluated on its own;
  failures are collected (`configReportError`) and shown in `*config-errors*` once the first buffer exists.
  If any error occurred, `ensureEmergencyBindings()` adds minimal keys (move, type, save, open, quit)
  for those not already bound.
* `~/.narval` is `NARVAL_HOME` or the home directory's `.narval`; the installed data directory
  (default `config/`, `packages/`, `assets/`) is found next to the binary or via `NARVAL_DATA_DIR`
  (`utilNarvalDir`, `utilDataDir` in `utils.c`). Bundled packages load from the install, and a package
  of the same name in `~/.narval/packages` wins.
* `narval --sync-packages` runs the same load with `E.batch = 1` (no screen, messages on stdout).
* `narval --no-config` (`E.no_config`) skips it: only the emergency bindings of `init.c` are there.
* A wrong argument reaching a Lisp accessor (`lisp_string()` of a number, ...) ends the innermost
  evaluation with an error (`lisp_check_type_`, `LispTrap` in `lisp.h`), by `longjmp`: a builtin should
  read its arguments before it allocates or changes anything. Code that runs Lisp outside of a config
  file reports the error with `lispErrorMark()` / `lispErrorReport()` (`config_load.h`).

### 5.2 One tick of the run loop

`editorRunLoop()` in `src/core/editor_op.c` (the daemon has its own, `daemonRunLoop()`):

1. `editorRunPendingConfigReload()`: a requested `(config-reload)` happens **here**, never inside Lisp.
2. `lispGcMaybeCollect()`: the Lisp heap is collected **only here**, between ticks, when no Lisp value
   sits in a C local variable.
3. Poll the window size (`getWindowSize`) and re-layout if it changed. There is no SIGWINCH handler.
4. `projectSyncActive()`: make the active buffer's project current.
5. Collect every stream to wait on: keys (index 0), each terminal pane's pty, each LSP server's stdout,
   each debug adapter, each background process (`editorWatchStreams`).
6. `screenWait(..., 50 ms, ...)`.
7. `editorHandleStreams`: feed terminal output through `ansiParserFeed`, `lspPoll`, `dapPoll`, finished
   background processes.
8. If a key is ready: `editorProcessKeypress()`.
9. `editorTick()`: `lspFlushWrites`, the completion/sync/decoration debounces, `lspInstallTick`,
   `wordCompletionTick` / `wordIndexTick` (the project's words, read a few ms per tick), `projectSearchTick`
   (the background `git grep`), `dapTick`, `autosaveTick`, `fileCheckDiskChanges`, `debugLogTick`.
10. `editorRefreshScreen()` (unless an exit was requested).

Because the wait is 50 ms and nothing else is timer-driven, **all time-based behaviour is a debounce
checked in `editorTick`**, using `os_monotonic_ms()`.

### 5.3 A key press

`editorProcessKeypress()` in `src/core/input.c`, in order:

1. `splitScreenSyncCursor()`, then `editorReadKey()` (`terminal.c`): first a macro being replayed, else
   `readUtf8Char()` (`key_reader.c`), which turns xterm escape sequences into one `Utf8Char`.
   Modified keys become `MOD_KEY` + modifier bits + base key; `keyToString()` names them (`"CTRL-ALT-x"`).
2. **Modal consumers get the key first**, in this order: buffer switcher, generic list popup, file finder,
   completion popup (ENTER accepts, unless it holds only the project's words and nothing was picked with
   CTRL-n / CTRL-p yet), LSP hover/signature popup.
3. Mouse reports: a binding for `"WHEEL-UP"` / `"MOUSE-LEFT"` / `"MOUSE-DRAG"` wins, else `mouseDefault`
   (a click, double/triple click and drag build the selection as the buffer's mark and cursor).
4. **`executeKeyBind(keyToString(c))`**: finds the binding whose `key_sequence` matches and whose prefix is
   the pending `E.prefix_state` or the global `"*"` prefix; a binding scoped to the buffer's file
   extension beats a global one. It evaluates the stored Lisp value as a call. Afterwards the prefix is
   reset to `no-prefix` unless the command changed it or the prefix is *sticky*.
5. Otherwise `keyFallback()` (unbound Ctrl+Up acts as Up, unbound Alt+a types `a`).
6. A terminal buffer forwards the key to its shell (`ptyForwardKey`); a half-typed chord is consumed first.
7. A pending prefix with no match swallows the key (it must not be typed into the file).
8. Else a printable key is inserted (`bufferInsertChar`) and, with LSP on, completion is scheduled
   (debounced, 120 ms); a word character also starts the word-completion timer (`WORD-COMPLETION`), whose
   words fill what the server left of the popup, or are all of it without a server.

To add a command you almost never touch this file; you add a builtin and a `map-key` line
(see [WHERE-TO-CHANGE.md](WHERE-TO-CHANGE.md)).

### 5.4 Drawing a frame

`editorRefreshScreen()` in `src/core/output.c` builds the **whole frame as an ANSI string** in a growable
buffer (`struct abuf`, `append_buffer.c`):

```
hide cursor, home, theme background
splitScreenSyncCursor, editorScroll
editorDrawAllPanes -> editorDrawPane for each pane:
    gutter (line numbers + diagnostic / git / debugger marks), sticky scroll rows,
    syntax highlighting (highlight_line per row), selection, inlay hints,
    inline diagnostics, debugger inline values, or termRenderRow for terminal buffers
status bar (status_bar.c), message bar
popups: LSP info, completion, buffer switcher, list popup, file finder, which-key
cursor position, show cursor
```

If the frame differs from the last one (`screenFrameChanged`), `screenDiffWrite()` replays it onto a
shadow copy of the screen and **writes only the rows that changed**; anything it can't model falls back to
the full frame. The result goes to `screenWrite()`, i.e. the active `ScreenDriver`.

### 5.5 Three screens, one editor: `ScreenDriver`

```mermaid
flowchart LR
  frame["editorRefreshScreen<br/>ANSI frame"] --> sd["screenWrite"]
  keysq["screenReadKeys<br/>xterm key bytes"] --> keyreader["readUtf8Char"]

  sd --> t["terminal driver<br/>os_term_write"]
  sd --> dw["daemon driver<br/>frame 'O' to the client socket"]
  sd --> g["gui driver<br/>ansiParserFeed into a cell grid"]

  g --> sdl["SDL3 + SDL3_ttf<br/>glyph textures, boxes, shadows"]
  sdlev["SDL key and mouse events"] --> bytes["guiKeyBytes, SGR mouse reports"] --> keysq
  tk["terminal keystrokes"] --> keysq
  dc["client frame 'I'"] --> keysq
```

`ScreenDriver` (`src/term/screen_driver.h`, `src/term/screen_driver.c`) has `write`, `read_keys`, `size`, optional `wait`, `restore`, and
`draws_shadows`. `screenSetDriver()` swaps it. **Never call `os_term_*` from editor code; go through
`screenWrite`, `screenReadKeys`, `getWindowSize`.** That one rule is why the daemon and the GUI cost the
features nothing.

The GUI is special in a useful way: it **parses the editor's own ANSI output** with the terminal pane's
parser (`ansi_parser.c`, on a `TermScreen` of the window's own rows) into a grid of cells and draws the grid. Keys go back the other way as the bytes
a terminal would send. So a new popup or colour works in `narval-gui` with no GUI code. What the GUI adds:
box-drawing fitted to the cell (`gui_draw.c`), soft popup shadows (`draws_shadows`), cursor glide, font
faces and fallbacks (`gui_font.c`), a title bar in the theme colour (`os_window.c`).

---

## 6. The Lisp layer

**Interpreter.** `src/lisp/lisp.h` is Justin Meiners' header-only Scheme-like interpreter (MIT), vendored
and modified (a copying garbage collector with a root-visitor, optional mmap'd heap pages).
`src/lisp/lisp_lib.h` is its Scheme standard library, generated from Scheme sources. Only `src/lisp/lisp_impl.c`
defines `LISP_IMPLEMENTATION`; everything else sees the declarations. `init.c` reaches the interpreter's
global environment and error port through three small accessors in `lisp.h` (`lisp_global_env`,
`lisp_error_port`, `lisp_set_error_port`).

**Builtins.** A builtin is a C function `Lisp f(Lisp args, LispError *e, LispContext ctx)`, registered with
`registerBuiltin("kebab-name", f)`. About 200 are registered by `initBuiltins()` (`src/core/init.c`), which calls one function per file:
`builtinsCoreRegisterBuiltins()`, `…Move…`, `…Edit…`, `…Buffers…`, `…Lsp…`, `…System…`, `…Syntax…`, `…Debug…`
(declared in `builtins.h`). `project.c` and `status_bar.c` register their own through
`projectRegisterBuiltins()` / `statusBarRegisterBuiltins()`.
The implementations live in `builtins_core.c` (key bindings, hooks, macros, quit), `builtins_move.c` (movement,
search), `builtins_edit.c` (read/modify text), `builtins_buffers.c` (buffers, panes, terminals, prompts),
`builtins_lsp.c`, `builtins_system.c` (files, processes, strings, log), `builtins_syntax.c` (theme, syntax
rules), `builtins_debug.c` (debugger), and in the module that owns the feature. The Lisp-callable names are documented for users
in the wiki's `Builtins.md`.

**Key bindings** are `struct keyBind_t { key_sequence, prefix_id, command, extensions }`. `command` is the
**evaluated** Lisp value (a function or a quoted form), kept alive across garbage collections.

**Hooks**: `(add-hook "event" fn)` stores `{event_name, callback}`; C fires them with
`runHooks("event", args)`. A hook that errors is logged and swallowed. Events today: `buffer-opened`,
`before-save`, `after-save`, `lsp-ready`, `buffer-killed`, `after-init`, `config-reloaded`, `project-open`,
`project-switch`, `terminal-exited`, `compilation-finished`, plus the debugger's `debug-stopped` / `debug-exited`.

**Settings** are one table in `settings.c` (name, type, default, minimum, target field, doc). The same
table feeds `describe-variable`, the `*settings*` list (`CTRL-x c s`), and the project-config template.
Settings are *read* from the Lisp environment after `init.lisp` loads, **into `E.constantes`**; a project
with its own config has its own copy (`Project.constantes`) swapped in while it is current.

**Garbage collection.** The collector moves objects. Therefore:

* It only runs between ticks (`lispGcMaybeCollect`), when no Lisp value is held in a C local.
* Every Lisp value that C code **keeps** (key bindings, hooks, the list popup's callbacks, buffer locals,
  project environments, async-process callbacks, status-bar segments, the config snapshot, the daemon's
  per-window popups) must be reported to the collector in `visitRoots()` in `src/core/lisp_gc.c`.
  **If you store a `Lisp` in a struct, add it there**, or it will dangle after the next collection.
* `-DNARVAL_LISP_GC_STRESS` collects on every tick, to flush out missing roots.

**Config reload** (`CTRL-x c r`, `editorReloadConfig` in `init.c`) restores the Lisp environment to the
snapshot taken just before `init.lisp` first ran, clears key bindings, hooks, language servers, syntax
rules, the theme, status bar layout and loaded packages, and loads the config again. Buffers, panes,
running servers and terminals survive.

**Self-documentation**: `describe-key`, `describe-function`, `describe-variable`, `key-bindings` are in
`describe.c` and `settings.c`; the which-key panel (`which_key.c`) walks `E.key_binds` and the global
environment to list commands.

---

## 7. Where each feature lives (one line each)

The deep dives are in [SUBSYSTEMS.md](SUBSYSTEMS.md).

| feature | main files | one-sentence design |
|---|---|---|
| Text model, undo, mark, git gutter | `buffer.c`, `buffer_undo.c`, `buffer_edit.c`, `buffer_git.c`, `editor_op.c` | row/char model; undo entries are self-inverting with group ids; every edit funnels through `bufferRowInsertChar`, `bufferInsertRow`, `bufferApplyTextEdit` |
| Files | `file_io.c`, `autosave.c` | open/save (CRLF kept, atomic save via temp file + rename), disk-change detection, autosave copies in `~/.narval/autosave` |
| Panes | `split_screen.c` | flat rectangle array, per-pane cursor, sidebar split |
| Terminal panes | `pty_session.c`, `ansi_parser.c`, `term_render.c` | a pty feeds an ANSI parser that writes into a `TERMINAL_BUFF`'s rows, which it is lent as a `TermScreen` |
| Highlighting | `syntax_highlighter.c` | generic engine; **no built-in language**, every language registers rules from a package |
| LSP | `lsp_client.c` + `lsp_sync.c`, `lsp_requests.c`, `lsp_symbols.c` (the client), `buffer_lsp.c`, `lsp_ui.c`, `lsp_install.c` | one client per server command, JSON-RPC over stdio, debounced sync |
| Debugger | `dap.c`, `breakpoints.c`, `debug_ui.c`, `builtins_debug.c` | DAP client, one session per project, panel is a scratch buffer |
| Projects | `project.c`, `project_search.c`, `file_finder.c`, `project_files.c` | nearest marker directory; per-project config evaluated only when trusted |
| Build runner | `compile.c`, `compile_parse.c`, `packages/compile` | one command at a time streamed into a read-only `*compilation*` buffer; a parser turns lines into places (`file:line:col`, tracebacks, `-->`, make's directories) and severity, the package keys and finds the tasks |
| Packages | `packages.c` + `packages/package` | C does load order and versions; install/update/lock is Lisp in the `package` package |
| Daemon | `daemon.c`, `daemon_client.c`, `daemon_frame.c` | one process, a view per window swapped into `E` |
| GUI | `src/gui/*`, `os_window.c` | an SDL window implementing `ScreenDriver` |
| Memory | `gutils.c`, `memory_inspector.c`, `debug_log.c` (+ `debug_view.c`) | `galloc` tracking, in-memory log ring |

---

## 8. The OS boundary

`src/os/os.h` is the only way the editor reaches the system. It is organised in sections: process
lifetime and identity, time, streams and waiting (`OsStream`, `os_wait`), the terminal, programs
(`OsProc`), terminal panes (`OsPty`, forkpty on Unix and ConPTY on Windows), sockets (`OsServer`, `OsConn`,
used by the daemon and by debug adapters over TCP), files and directories, the clipboard.

Conventions that are the same on every platform: strings are UTF-8; paths use `/` (the Windows backend
converts; use `os_path_to_slashes`); returned memory is `galloc`'d; keyboard input arrives as xterm byte
sequences (the Windows backend synthesises them from console events); terminal output is UTF-8 with
ANSI escapes.

Two checks keep the boundary honest: the compiler flags (a POSIX call outside `src/os/` is an
implicit-declaration **error**) and `tools/check_os_boundary.sh` (no OS header, no `#ifdef _WIN32` /
`__APPLE__` / `__linux__` outside `src/os/`; `cJSON` and `lisp.h` exempt). `src/os/os_window.c` is the
one GUI-only OS file (title-bar colour through Objective-C on macOS, DWM on Windows).

---

## 9. What is *not* here

* There is no plugin ABI. Extension is Lisp (and the editor is its own host).
* There is no threading in the editor. Do not add a thread without reading how `gLock()` is used.
* The language servers, debug adapters, `git`, `grep`, `find` are **external programs**, started
  from an argument vector, never through a shell (`subprocess.c`, `async_process.c`,
  `os_proc_spawn`). `(shell-run ...)` is the one deliberate exception.
