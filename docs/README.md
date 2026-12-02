# Narval developer guide

An onboarding pack for working on narval itself: a map of the code, recipes for the common changes,
the build and test loop, the house rules, and a proposal for splitting the codebase into parts.

Written from the source at commit `38ac627` (version 4.2.0, branch `develop`, 2026-12-02) and brought up to
date with the first four phases of the split (branch `refactor/modularize`). It describes the code as it
is; where something is a judgement or a guess, it says so.

## Read in this order

| # | file | read it when |
|---|---|---|
| 1 | **[ARCHITECTURE.md](ARCHITECTURE.md)** | first. The mental model, the diagrams, the run loop, the key-press and drawing paths, the Lisp layer. 15 minutes |
| 2 | **[WHERE-TO-CHANGE.md](WHERE-TO-CHANGE.md)** | you have a task: add a command, a setting, a language, a popup, an LSP feature... |
| 3 | **[WORKFLOW.md](WORKFLOW.md)** | before your first build, and before calling something done |
| 4 | **[CONVENTIONS.md](CONVENTIONS.md)** | before your first commit: the enforced rules, naming, comments, "things that look like bugs" |
| 5 | [SUBSYSTEMS.md](SUBSYSTEMS.md) | you are changing buffers, panes, terminal panes, LSP, the debugger, projects, packages, the daemon or the GUI |
| 6 | [SOURCE-MAP.md](SOURCE-MAP.md) | "what is this file?" and "which files are the tangled ones?" |
| 7 | [SPLIT-PLAN.md](SPLIT-PLAN.md) | the split of the codebase into libraries: phases 0 to 3 are done, 4 and 5 are proposed |

User-facing documentation (features, every Lisp builtin, key bindings, packages) is the wiki
(`narval.wiki`, a separate git repository). It is accurate and detailed; this guide does not repeat it.
`Development.md` there covers the same ground as WORKFLOW from the user's side.

## Ten things to know before you touch anything

1. **One process, one thread, one global `E`** (`EditorConfig`, `include/data.h`, which holds only that struct). A tick is 50 ms; every
   time-based feature is a debounce checked in `editorTick`.
2. **Lisp is the control plane.** A key binding stores a Lisp value; C builtins are the verbs; features
   like git, dired and the dashboard are Lisp packages. Config errors are per form, never fatal.
3. **One screen interface.** The editor writes ANSI frames and reads xterm key bytes through
   `ScreenDriver` (`screen_driver.h`): the terminal, the daemon's client windows and the SDL window are three drivers.
   Anything you draw works in all of them.
4. **The OS boundary is a hard rule**: only `src/os/` includes OS headers (`os.h` is the contract). Above it
   the code is layered into libraries (`narval-base`, `-lisp`, `-term`, the editor), also checked by tests.
5. **Every allocation is `galloc`/`gfree`**; two `meson test` entries enforce both rules.
6. **Lisp's GC moves objects.** A `Lisp` value that C keeps must be registered in `src/lisp_gc.c`.
7. **Text changes go through the buffer primitives**, never by writing `Row`s: undo, LSP sync,
   breakpoints and highlighting hang off them.
8. **`x` is a character index**, not a byte offset or a screen column.
9. **All per-window state must be in `ClientView`** (`daemon.c`), or daemon windows leak state into
   each other.
10. **Features arrive as: C + `config/init.lisp` + README + wiki + a test + `TODO.md`.**

## Diagrams in this pack

Mermaid diagrams (rendered by Gitea, GitHub, and most Markdown viewers): the module map and the run
loop (ARCHITECTURE §2), startup (§5.1), screen drivers (§5.5), terminal panes, LSP lifecycle, daemon
(SUBSYSTEMS), and the target layering (SPLIT-PLAN §4).

## Keeping this current

These files describe structure that changes. When you add a module, move a file or change the run
loop, update [SOURCE-MAP.md](SOURCE-MAP.md) and the relevant section. A cheap drift check: every file in
`src/` and `include/` should appear in SOURCE-MAP, and every `registerBuiltin` name should appear in the
wiki's `Builtins.md`.
