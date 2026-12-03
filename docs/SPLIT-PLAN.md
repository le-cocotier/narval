# Should narval be split into parts? A concrete plan

**Status: phases 0 to 3 are done, on the branch `refactor/modularize` (not merged), and the source files have
been moved into folders on top of it (`refactor/folders`: `src/base/`, `src/lisp/`, `src/term/`, `src/core/`, ...).
Phases 4 and 5 are still proposals and have not been started.** Giorgio asked whether the project should fragment into
several parts, said on seeing the first answer that it would be a good step, and approved "phases 0 to 3".
The rest of this document is the plan as it was written, from the checkout at commit `38ac627` (branch
`develop`, 7 files modified and uncommitted); the section below says what the work found.

## What phases 0 to 3 did, measured

Same sandbox as the baseline (Linux x86_64, gcc 13.3, 4 cores, default debug build), against `38ac627`.

| | before | after phases 0 to 3 |
|---|---|---|
| `meson test` | 75 tests: 66 OK, 9 skipped | 79 tests: 70 OK, 9 skipped, 0 failed (plain and sanitizer builds); the debug build also runs `pty-memory-inspector` |
| tests added | | `layers`, `link-base`, `link-lisp`, `link-term` |
| Windows (mingw cross build) | builds | builds, including the three link tests; not run (no Wine here) |
| source files | 52 `.c` files side by side in `src/`, 71 headers in `include/`; 38,369 lines of C | 70 `.c` files in 15 folders of `src/`, each header beside its `.c`; 38,917 lines (the folders are in [SOURCE-MAP](SOURCE-MAP.md#the-folders-and-the-libraries)) |
| largest files | `builtins.c` 4,170, `completion.c` 3,828, `buffer.c` 2,315, `utf8.c` 1,088 | `dap.c` 2,027, `lsp_requests.c` 1,384, `project.c` 1,244, `buffer.c` 1,142 (`cJSON.c`, vendored, 2,875) |
| `src/core/data.h` | 944 lines, every type | 134 lines, `EditorConfig` only, plus nine `*_types.h` headers |
| layer rule violations | 16 | 0 (`check_layers.sh --strict`, a test) |
| libraries | `narval-os`, `narval-core` | `narval-os`, `narval-base`, `narval-lisp`, `narval-term`, `narval-core`; the first four link by themselves |
| `ready in N ms` (median) | 47 | 50 (runs from 42 to 68: noise) |
| clean build of `narval` (median of 3) | 1.16 s | 1.44 s |
| clean build, every target (median of 3) | 1.88 s | 2.30 s |
| binary text size | 727,186 bytes | 730,441 (+0.4%) |
| global symbols of `narval` | 921 | 962: none lost. The 41 new ones are the helpers the split files share (declared in `lsp_internal.h`, `buffer_internal.h`), the `builtins*RegisterBuiltins` functions, and a few new functions (`bufferTermScreen`, `textRowInsert`, `screenSize`, ...) |

Three things the numbers say that the plan did not promise to hide:

* **A clean build is about 20% slower.** There are 21 more compile units, each reading its own headers.
  Nothing here is slow in absolute terms.
* **The header split did not reduce rebuilds.** Touching a type header still recompiles 98 to 111 of 127
  compile units, against 99 of 106 for `data.h` before: `buffer.h` and `data.h` still reach almost everything,
  and they include the type headers. What the split bought is that the libraries compile without them. Cutting
  the rebuilds needs `buffer.h` and `data.h` to stop being included everywhere, which is phase 4's work.
* **`narval-gui` was not built or run.** SDL3 is not installed in the sandbox. Every GUI source and
  `test/test_gui.c` were type-checked against SDL3's headers (syntax only, no link), and the GUI's one real
  code change (it keeps its own grid and lends it to the parser, instead of a fake `Buffer`) is in the
  commit "ansi_parser works on a TermScreen, not on a Buffer". It needs a build and `meson test gui` on a
  Mac before merging.

---

## 1. The recommendation in five lines

1. **Yes, split, but into libraries and files inside this one repository.** Do not split into separate
   repositories, executables or processes. The repository already has the right outer shape; its
   *inside* is what is tangled.
2. **Start with three cheap, mechanical, behaviour-neutral steps**: break up `data.h`, break up the
   three giant files (`builtins.c`, `completion.c`, `buffer.c`), and put guard rails in place so the new
   boundaries can't rot (§5, phases 0 to 2).
3. **Then carve out the three parts whose seams already hold**: a Lisp library, a "base" library (galloc,
   utilities, JSON-RPC, subprocess) and a terminal-emulation library (§5, phase 3).
4. **Stop and decide** before cutting the text model, the LSP client or the debugger out
   (phases 4 and 5): those need real interface work and the payoff is smaller.
5. **Do not touch the global `E` singleton yet.** It is the deepest knot (~1,400 uses in 37 files) and the
   reason the daemon has to swap state in and out; it is a separate project, not part of this one.

## 2. What the code looks like today (measured)

**Already split, and it works:**

| boundary | how it is held |
|---|---|
| OS vs editor | `src/os/os.h`, two implementations, enforced by compiler flags and `tools/check_os_boundary.sh` |
| editor vs window | `ScreenDriver` + `narval-gui` library; the GUI knows nothing about commands |
| editor vs main | `narval-core` static library = everything but `main()`, which is how about 25 test and fuzz executables link it |
| editor vs features | Lisp packages; ~25 of them, loaded at run time |
| editor vs servers | LSP, DAP, git, grep are separate processes |
| daemon protocol | `daemon_frame.h`, 73 lines, tested alone |

**Tangled:**

| finding | numbers |
|---|---|
| One header declares everything | `src/core/data.h`: 944 lines, ≥45 of 53 core translation units include it (directly or through `buffer.h`, `builtins.h`...). It defines text, terminal, LSP, popup, project, theme and editor-state types together |
| One global state | `EditorConfig E`: about 1,400 `E.` references across 37 files. Worst: `split_screen.c` 179, `builtins.c` 174, `init.c` 142, `project.c` 107, `list_popup.c` 91, `daemon.c` 74, `which_key.c` 74 |
| Giant files | `builtins.c` 4,199 lines (≈170 functions across a dozen topics), `completion.c` 3,828 (the *entire* LSP client), `buffer.c` 2,315 (text model **and** undo **and** git gutter **and** LSP server start), plus the two OS files at 3,213 and 2,069 |
| Upward calls from the "low" modules | `buffer.c` makes about 90 calls into other modules: the LSP client (22), the status bar (21), split_screen (15), the highlighter (9), breakpoints (7), prompts (7), and some into hooks, projects, autosave and terminal sessions. `completion.c` calls into buffers, projects and hooks. The `project*` functions are used from 16 other files |
| One file hosts the interpreter | `src/core/init.c` defines `LISP_IMPLEMENTATION`, so a 5,500-line library is compiled inside the file that also sets up the editor; it forces a `#pragma` around `-Wdeclaration-after-statement` and forbids `init.c` from including `syntax_highlighter.h` (a `TokenType` name clash, noted in the file) |

**Already clean (zero `E.` references), so cheap to lift out:** `ansi_parser.c`, `term_render.c`,
`screen_diff.c`, `pty_session.c`, `jsonrpc_stream.c`, `cJSON.c`, `subprocess.c`, `project_files.c`, `utils.c`,
`gutils.c`, `append_buffer.c`, `breakpoints.c`, `packages.c`, `daemon_frame.c`, `daemon_client.c`,
`builtins_edit.c`, `builtins_debug.c`. That is 17 of 52 files.

**Existing patterns the plan reuses** (the author has already been inverting dependencies this way):
`breakpointsSetListener`, `dapSetWindowHooks`, `editorSetConfigReloadListener`, `ScreenDriver`,
`LispRootVisitor`, and the `...RegisterBuiltins()` functions.

## 3. Why split at all, honestly

| gain | how real is it |
|---|---|
| **Fewer rebuilds.** Touching `data.h` recompiles nearly everything | Real but modest today (38k lines; I did not time a build). Becomes noticeable as the code grows |
| **Findability and onboarding.** "Where is the LSP code?" has one answer | Real, and the main reason for phases 1 and 2 |
| **Enforced layering.** A check like `check_os_boundary.sh` for the rest | Real. Without it any split decays within months |
| **Smaller tests.** `test_utf8` would not need the whole editor linked in | Small |
| **Reuse.** The terminal emulator, the JSON-RPC/LSP client and the Lisp-in-C setup are each useful alone | Speculative: only if a second front-end or tool is planned |
| **Cleaner Lisp build.** Interpreter in its own file with its own warning flags | Real, small, nearly free |

Costs and risks are in §7.

## 4. Target structure

```mermaid
flowchart TB
  exes["narval and narval-gui<br/>(main.c)"]

  subgraph editor["narval-core: the editor (shrinks over time)"]
    ed["input, output, init, builtins_*, project*, daemon*,<br/>packages, popups, which_key, status_bar, split_screen,<br/>lsp client + lsp_ui, dap + debug_ui, buffer, file_io"]
  end

  term["narval-term<br/>ansi_parser, term_render, screen_diff<br/>(phase 3)"]
  lispl["narval-lisp<br/>lisp_impl.c: the interpreter<br/>(phase 3)"]
  base["narval-base<br/>galloc, utils, utf8 chars, cJSON,<br/>jsonrpc_stream, subprocess,<br/>project_files, append_buffer<br/>(phase 3)"]
  osl["narval-os<br/>os_posix or os_win32<br/>(exists)"]
  gui["narval-gui<br/>(exists)"]

  exes --> editor
  exes --> gui
  gui --> term
  editor --> term
  editor --> lispl
  editor --> base
  term --> base
  lispl --> base
  base --> osl
  gui --> osl

  later["possible later, phases 4 and 5:<br/>narval-text, narval-lsp, narval-dap"]
  editor -.-> later
```

**The one rule** (checked by a script, like the OS boundary): *a library may only include headers of its
own layer and layers below it, and uses no `E`.* The arrows above only go downward.

## 5. The phases

Each phase ends with a green `meson test` and can be merged on its own. They are ordered so that an
early stop still leaves the repository better than it started.

### Phase 0: prepare the ground (about half a day)

* **Commit or stash the 7 modified files** (`config/init.lisp`, `include/builtins.h`,
  `include/split_screen.h`, `src/builtins.c`, `src/init.c`, `src/split_screen.c`, `tools/pty_tests.py`; paths as they
  were before the files moved into folders),
  because phase 2 moves code out of three of them.
* **Merge, rebase or park the open branches.** 9 local branches are ahead of `develop` (and `main` has
  a commit `develop` lacks). 7 of the 9 touch at least one of the files phases 1 and 2 reshape
  (`builtins.c`, `completion.c`, `data.h`, `buffer.c`, `init.c`): `chore/cleanup-and-tests`,
  `claude/gui-window-update`, `feature/gui-window`, `feature/lsp-completion-filter`,
  `feature/modified-keys`, `feature/project-root-start` and `perf/lisp-interpreter`. Moving code under
  them turns every later merge into a conflict. Decide for each: merge now, or rebase after.
* **Record a baseline** on a clean `develop`: full `meson test`, wall-clock for a clean build, the
  `ready in N ms` startup line, binary size. These are the numbers each phase must not worsen.
* Add **`tools/check_layers.sh`** as a meson test, **in report mode at first** (prints violations, exits 0),
  so progress is visible and the rule is written down before it is enforced.
* Work on a branch `refactor/modularize`, one commit per move, **moves separate from edits** so Git's
  rename detection keeps `blame` usable.

### Phase 1: take `data.h` apart (about 1 day, low risk)

Move each group of types next to the others it belongs with, and leave `data.h` as an umbrella that
includes them all, so **no `.c` file has to change** for the build to keep working:

| new header | takes from `data.h` |
|---|---|
| `text_types.h` | `Utf8Char`, `Row`, `TermCellAttr`, `TERM_COLOR_RGB` |
| `term_types.h` | `TermParseState`, `TermParserState` |
| `lsp_types.h` | `LspState`, `LspPending`, `lspServerConfig_t`, `LspClient`, `CompletionItem`, `CompletionPopup`, `Diagnostic*`, `LspSymbol`, `LspInlayHint`, `LspInfoPopup` |
| `syntax_types.h` | `SyntaxWord`, `LanguageSyntax` |
| `layout_types.h` | `SplitMode`, `EditorPane`, `ScreenLayout` |
| `popup_types.h` | `BufferSwitcherPopup`, `ListPopup`, `FileFinder` |
| `config_types.h` | `Theme`, `struct const_t`, `prefix_t`, `keyBind_t`, `hookBind_t` |
| `project_types.h` | `Project` |
| `buffer_types.h` | undo types, `GitLineStatus`, `buffer_type`, `Buffer` |
| `data.h` (what remains) | `EditorConfig`, `struct abuf`, and the includes above |

Then, **gradually and file by file**, replace `#include "data.h"` with the narrowest header a file really
needs. Done when `data.h` is under ~200 lines and the include-count of `data.h` has fallen well below 45.
*Acceptance:* identical test results, identical binary behaviour; `check_layers` report shows fewer
cross-layer includes. *Rollback:* revert one commit.

### Phase 2: break up the giants (about 2 to 3 days, low risk, pure moves)

| today | becomes | notes |
|---|---|---|
| `builtins.c` (4,199) | `builtins_core.c` (keys, prefixes, hooks, quit, status), `builtins_move.c` (cursor, find, scroll, mouse), `builtins_buffers.c` (buffers, panes, scratch, explorer, terminals, popups), `builtins_lsp.c`, `builtins_system.c` (processes, files, paths, strings, logging), `builtins_syntax.c` (syntax rules, theme) | `builtins_edit.c` and `builtins_debug.c` already show the pattern |
| the ~200 `registerBuiltin` lines in `init.c` | one `xxxRegisterBuiltins()` per builtins file, called from `initBuiltins()` | `project.c` and `status_bar.c` already do this. Shrinks `init.c` and puts each registration next to its function. Adding a builtin becomes a one-file change |
| `completion.c` (3,828) | `lsp_client.c` (process, framing, dispatch, lifecycle, debounces), `lsp_sync.c` (didOpen/Change/Close), `lsp_requests.c` (hover, definition, references, rename, format, code action), `lsp_symbols.c` (symbols, inlay hints, struct layout, call hierarchy, decorations) | keep `completion.h` as the public header to start with |
| `buffer.c` (2,315) | `buffer.c` (lifecycle, rows, chars), `buffer_undo.c`, `buffer_edit.c` (regions, text edits), `buffer_find.c`, `buffer_git.c`, `buffer_lsp.c` (server lookup/start/sync) | the LSP-facing part becomes visibly separate, which is what phase 4 needs |
| `os_win32.c` (3,213), `os_posix.c` (2,069) | optional: `os_*_term.c`, `_proc.c`, `_pty.c`, `_fs.c`, `_net.c` | lower priority; skip unless you work in them often |

Also in this phase: **`src/lisp/lisp_impl.c`** takes over `#define LISP_IMPLEMENTATION` from `init.c`, compiled
with its own flags. That removes the warning-pragma workaround and the `syntax_highlighter.h` clash
(`init.c` can then include it normally). It is the smallest change in the plan and unlocks phase 3's Lisp
library.

*Acceptance:* full suite green on Linux, the Windows cross build compiles, **no function changed**
(`git diff -M --stat` shows pure moves; I would also diff the symbol tables of the binary before and after).

### Phase 3: the first real libraries (about 3 days, medium risk)

New meson targets, each with the "no `E`, nothing above me" rule enforced from here on:

| library | contents | the real work |
|---|---|---|
| **`narval-lisp`** | `lisp_impl.c` | none after phase 2 |
| **`narval-base`** | `gutils.c`, `utils.c`, `append_buffer.c`, `cJSON.c`, `jsonrpc_stream.c`, `subprocess.c`, `project_files.c`, the character helpers of `utf8.c` | `utf8.c` mixes character helpers with `readUtf8Char` (the key reader, which uses the screen driver and `E`): split it into `utf8.c` and `key_reader.c`. `debug_log.c` splits into the ring (base) and the `*debug-log*` view (editor). `jsonrpc_stream.c` includes `terminal.h` and `utils.h` today: trim |
| **`narval-term`** | `ansi_parser.c`, `term_render.c`, `screen_diff.c` | `ansiParserFeed(struct buffer_t *)` reaches into `Buffer` for `row`, `numrows`, `term_state`, plus `x`, `y` and `mark_y` (about 75 field accesses). Introduce a small `TermScreen` view (rows, count, state, cursor) that a `Buffer` can lend; then `narval-gui` can use it with no fake `Buffer` (it keeps `struct buffer_t screen` today, only to feed the parser). Covered by `test_ansi_parser.c`, `fuzz_ansi_parser` and the pty tests |

`narval-core` links these; tests that need only one of them link only it. **Stop here and re-evaluate.**

*Acceptance:* suite green, Windows build green, `ready in N ms` unchanged within noise, sanitizer suite
green, `check_layers` switched from report mode to **failing mode**.

### Phase 4 (optional, decide after phase 3): the text model as a library (about 4 to 6 days, medium-high risk)

`narval-text` = `buffer*.c`, `file_io.c`, `syntax_highlighter.c`, `autosave.c`, `utf8.c` (widths). To make
it stand alone, `buffer.c`'s roughly 90 upward calls must become **listeners** the owners subscribe to
(or go through a small host interface):

```c
typedef struct {
  void (*rows_inserted)(Buffer *b, int at, int count);   // breakpoints, split_screen, LSP
  void (*rows_removed)(Buffer *b, int at, int count);
  void (*row_moved)(Buffer *b, int from, int to);
  void (*text_changed)(Buffer *b, int row);               // highlighter cache, LSP sync
  void (*opened)(Buffer *b);  void (*closing)(Buffer *b); // LSP didOpen/didClose, hooks
} BufferListener;
void bufferAddListener(const BufferListener *l);
```

plus a tiny host interface (status message, prompt, hook) that the editor installs at startup and
tests stub. The observed call counts in `buffer.c` are: `lsp*` 22, `editorSetStatusMessage` 21,
`splitScreen*` 15, `syntaxHighlighterInvalidateAfter` 9, `breakpoints*` 7, `editorPrompt` 7, `runHooks` 2.
This is the phase where bugs can hide (an edit that forgets to notify one listener), so it needs the
buffer, LSP, debugger and pane pty tests to be green at each step. **I would only do it if there is a
concrete use** (a second front-end, a library other tools link, or text-model tests that must run fast).

### Phase 5 (not recommended now): LSP and debugger libraries, and replacing `E`

* `narval-lsp` (the client from phase 2) and `narval-dap` can become libraries once phase 4's listeners
  exist and they stop reading `E.lsp_*` directly. About a week each.
* Replacing `E` with an `Editor *` plus a per-window `View` removes the daemon's swap-in/swap-out
  trick and its class of "forgot to save this field per window" bugs, but touches ~1,400 references and
  is the riskiest change available. **A project of its own**, justified only by daemon bugs or an
  embedding use case.

## 6. What stays together on purpose

* **narval-gui stays in this repo and shares `main.c`.** It is 2,900 lines, adds one `ScreenDriver`, and
  every editor change must keep working in it.
* **The bundled packages stay in `packages/`**, versioned with the editor. External packages already
  have the package manager and lockfile. Splitting the bundled ones into their own repository would add
  a version-compatibility matrix for no user-visible gain.
* **The wiki stays its own repository** (it already is) and the website stays in `site/`.
* **No separate processes.** Language servers and debug adapters are already separate processes; turning
  the editor's own LSP client into another process would add IPC and latency to every keystroke's
  completion path for nothing.

## 7. Costs, risks, and how each is contained

| risk | likelihood | containment |
|---|---|---|
| Merge conflicts with open branches | **certain** if not handled | Phase 0: merge or rebase first; moves in separate commits; do phases 1 and 2 quickly, in one window |
| `git blame` noise from splitting files | certain | moves as separate commits; keep the umbrella header names; add the big move commits to a `.git-blame-ignore-revs` file |
| A "pure move" that isn't | low | compare symbol tables (`nm`) before and after; full suite + sanitizers each phase |
| Link cycles between static libraries | medium in phases 3 and 4 | Meson normally wraps static archives in a linker group on GNU ld, and macOS's linker copes with archive cycles, so cycles are not a hard blocker; but the design goal is acyclic, enforced by `check_layers.sh` so cycles don't creep in |
| Windows-only breakage (the CI cannot run Windows tests) | medium | cross-compile after every phase; run the Windows tests under Wine on an x86_64 machine or on Windows before merging phases 3 and 4 |
| Time sink | medium | each phase is independently valuable; phase 3's end is the planned checkpoint |
| Regressions in rarely exercised paths (daemon, GUI) | low in 1 to 3 | pty `daemon-*` tests and `test_gui`; look at the GUI by hand once per phase |

## 8. How I would work, if approved

* Branch `refactor/modularize` off a clean `develop`; one phase per pull request or merge; each commit
  small and described in the repo's `Area: what changed` style; nothing pushed or merged without you.
* Builds and tests run in a Linux sandbox from your checkout (the project already holds the `meson`,
  `ninja` and `pyte` wheels for it); the Windows cross build as well. macOS-only behaviour (Metal in the
  GUI, Terminal.app keys) I cannot run, so those get your eyes.
* After each phase I update these docs (the architecture map and source map change with the files) and
  `TODO.md`.

## 9. What I need from you

1. **Go / no-go on phase 0** (the prep): in particular what to do with the 7 uncommitted files and the
   9 branches ahead of `develop`.
2. **How far:** phases 1 and 2 only (safe, mechanical), through phase 3 (the first libraries), or
   through phase 4.
3. Whether a **second consumer** of the text model, the terminal emulator or the LSP client is planned.
   That is the thing that would change my recommendation on phase 4 and 5.

## 10. What I did not measure

Build time before and after (I did not run a timed clean build), the exact count of `buffer.c`'s
dependencies on `E` after splitting, and whether Windows' linker is happy with the library layout (it should
be, but only a build will say). Phase estimates are guesses; phase 0's baseline is there to replace them with
numbers.
