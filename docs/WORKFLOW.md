# Build, test, debug, release

The day-to-day loop. The wiki's `Development.md` is the user-facing version of the same; this one adds
the commands you will actually type, what each failure means, and the checklist for calling a change done.

## 1. Prerequisites

| need | for |
|---|---|
| `meson`, `ninja`, a C99 compiler (gcc or clang) | everything. MSVC is not supported |
| `python3` + `pyte` (`python3-pyte` / `pip install pyte`) | the `smoke` and `pty-*` tests. Without `pyte` the pty tests skip |
| `less`, `vim` | pty tests that run them in a terminal pane (skipped when absent) |
| `gdb` ≥ 14 (Linux), `lldb-dap` (macOS), `python3-debugpy` | the debugger pty tests (skipped when absent) |
| SDL3 + SDL3_ttf (`brew install sdl3 sdl3_ttf`; `libsdl3-dev libsdl3-ttf-dev`) | `narval-gui` and `test_gui`. Auto-detected; `-Dgui=enabled` makes them required, `-Dgui=disabled` skips |
| `mingw-w64` (+ `wine` on x86_64) | the Windows cross build and its tests |
| `clang` + `libclang-rt-dev` | real fuzzing (`-Dfuzzers=true`) |

## 2. Build

```bash
meson setup build                     # once
meson compile -C build                # → build/narval (and build/narval-gui if SDL3 is found)
build/narval some/file.c              # run it with YOUR ~/.narval
```

Keep **separate build directories per purpose**; they don't interfere (all are gitignored, as `build/*`
and `build-windows/*`; add any new name to `.gitignore`):

| directory | configured with | for |
|---|---|---|
| `build` | `meson setup build` | daily work |
| `build-debug` | `meson setup build-debug -Dbuildtype=debug -Dc_args=-DAPP_DEBUG` | `APP_DEBUG`: `~/.narval/debug.log`, the memory inspector (`CTRL-x m`), the exit leak report. Same as `./install.sh --debug` |
| `build-san` | `meson setup build-san -Db_sanitize=address,undefined -Db_lundef=false` | memory errors, UB, leaks at exit |
| `build-windows` | `meson setup --cross-file cross/mingw-w64.ini build-windows` | `narval.exe` from Linux |
| `build-fuzz` | `CC=clang meson setup build-fuzz -Dfuzzers=true -Db_sanitize=address,undefined -Db_lundef=false` | libFuzzer |

> `-g` is always on (`add_project_arguments('-g')`), so a release-style build is still debuggable in gdb/lldb.

### Running the editor without touching your own config

The tests do it with two environment variables; so can you:

```bash
export NARVAL_HOME=$(mktemp -d)           # stands in for ~/.narval (it is seeded on first start)
export NARVAL_DATA_DIR=$PWD                # the repo's config/, packages/, assets/
build/narval
```

`narval` finds its data (default config, bundled packages, splash) next to the binary, in
`../share/narval`, or in `NARVAL_DATA_DIR`. Bundled packages are loaded from there; a package of the same
name in `$NARVAL_HOME/packages` wins. `./install.sh --dev` instead symlinks `~/.narval/packages/*` to
the checkout so a Lisp edit applies after a restart (it then shows in `git status`).

## 3. Test

```bash
meson test -C build --print-errorlogs          # everything (a few minutes: the pty tests are slow)
meson test -C build --list                     # every name
meson test -C build buffer utf8                # just those
meson test -C build --suite pty                # all 48 end-to-end tests
meson test -C build pty-debugger-gdb -v        # one end-to-end test, verbose
```

What each group tells you when it fails:

| failing test | probably means |
|---|---|
| `os-boundary` | an OS header or `#ifdef _WIN32`/`__APPLE__` outside `src/os/` — move it behind `src/os/os.h` |
| `galloc` | `malloc/free/strdup/...` outside `src/base/gutils.c` — use `galloc/gfree`. Raw memory a C API returns: copy it into a galloc block right away and mark the line `// galloc: raw` |
| `buffer`, `utf8`, `keys`, `ansi_parser`, `highlight`, `settings`, ... | a logic regression; run with `-v` for the `file:line: CHECK(...)` message |
| `layers`, `link-base`, `link-lisp`, `link-term` | a library of `narval-base`/`-lisp`/`-term` includes a header above its layer, uses `E`, or calls something defined above it ([CONVENTIONS](CONVENTIONS.md), rule 6). `layers` names the file and the header; the `link-*` ones print the undefined symbol |
| `config_reload` | something the config sets up isn't forgotten on reload (see `forgetConfig` in `init.c`) |
| `lsp_*`, `dap`, fuzz corpus | protocol parsing or state handling; fuzz failures print the input |
| `smoke` | the editor can't start, type, save and exit cleanly (or a sanitizer report) |
| `pty-*` | a visible behaviour changed; the failure prints **the screen** as pyte sees it |
| `package-manager`, `installed` | package install/lock logic, or first-start seeding of `~/.narval` |
| `gui` | `narval-gui` can't start under SDL's dummy driver |

Notes:
* Every pty test has a SIGALRM watchdog. Deadlines are multiplied by `NARVAL_TEST_TIME_SCALE`
  (default 3); raise it on a slow machine or under sanitizers.
* A pty test quits the editor and checks the exit status, so **under a sanitizer build any report fails it**.
* When something fails and you are iterating, re-run only that test, not the suite.

### Sanitizers

```bash
meson setup build-san -Db_sanitize=address,undefined -Db_lundef=false
meson compile -C build-san && meson test -C build-san --print-errorlogs
```

Everything outside `src/os/` is identical on every platform, so Linux or macOS finds nearly all of it.
For the Windows layer use an MSYS2 **CLANG64** shell (gcc has no ASan on Windows). Suppressions for the
GUI (SDL, fonts) are in `tools/lsan-gui.supp` and `tools/valgrind-gui.supp`.

### Windows

```bash
meson setup --cross-file cross/mingw-w64.ini build-windows && meson compile -C build-windows
meson setup --cross-file cross/mingw-w64.ini --cross-file cross/wine.ini build-windows   # tests under Wine
```

Wine runs the Windows tests only on an **x86_64 host**. CI's runner is ARM64, so CI only compiles and runs
the OS-boundary check. **Whenever you change `src/os/os_win32.c`, run its tests under Wine (or on Windows)
yourself.**

## 4. Debugging narval itself

| symptom | look at |
|---|---|
| a config error | the status bar, `*config-errors*`; `~/.narval/lisp_log.err` holds the interpreter's own text |
| anything that happened since start | `CTRL-x h l` (`*debug-log*`, levels error/warn/info/debug) or `(log-message ...)` from Lisp |
| LSP or DAP traffic | debug-level lines in the log; in an `APP_DEBUG` build, `~/.narval/debug.log` has full messages |
| a hang | the run loop waits at most 50 ms, so a hang is something blocking: grep for `lspAwaitResponse`, `runArgvCapture*` (synchronous, with deadlines), prompts (nested loops) |
| a crash | `build-san`, then `gdb --args build/narval file` (the daemon: `narval --daemon --foreground`) |
| a leak | `build-debug`: exit report `~/.narval/memory-at-exit.log`, or `CTRL-x m` live with a baseline |
| something that depends on the Lisp GC | `-Dc_args=-DNARVAL_LISP_GC_STRESS` collects every tick; a missing root in `lisp_gc.c` then shows at once |
| daemon | log in `~/.narval/daemon-NAME.log`; `narval --daemon --foreground` keeps it in your terminal |

## 5. Branches, commits, docs

What the repository shows (from `git log`, the CI files and the project notes):

* **`develop`** is the working branch; **`main`** receives releases. CI runs on pushes to both. Feature
  work lives on `feature/*`, fixes on `fix/*`, plus `chore/*`, `perf/*`, `ci/*`, `test/*`. `main`'s last
  commit (`version 4.2.1`) is a single large commit, so releases look like squashes.
* **Commit subjects** are one plain sentence of what changed, usually `Area: what changed`:
  `Config reload: CTRL-x c r (config-reload) loads init.lisp again`,
  `Terminal panes: keep 10000 lines of scrollback, not all of it`.
* A feature commit typically touches, together: the C, **`config/init.lisp`** (setting or binding as a
  commented example), **`README.md`** (feature list), a **test**, and the **wiki** (a separate commit in
  `narval.wiki`). Open work goes in **`TODO.md`** (code refers to it as `TODO(TODO.md): ...`).
* Two remotes exist: self-hosted Gitea (primary, with CI on the `giorgio-runner` ARM64 runner, wiki and
  releases) and a GitHub mirror (release packages and the website's Pages workflow).

### Definition of done

Before calling a change finished:

- [ ] `meson compile -C build` has no new warnings (the core is `-std=c99`; declarations at the top of functions)
- [ ] `meson test -C build --print-errorlogs` passes (at least `os-boundary`, `galloc` and the relevant units)
- [ ] touched `src/os/` or `meson.build` → also the MinGW cross build; touched `os_win32.c` → Windows tests under Wine
- [ ] touched memory handling, buffers, the parsers or the daemon → `build-san` suite
- [ ] touched anything drawn → try it in the terminal **and** `narval-gui`
- [ ] user-visible → README feature line, `config/init.lisp` comment, wiki page, `TODO.md` updated
- [ ] a new test for the behaviour (§15 of [WHERE-TO-CHANGE](WHERE-TO-CHANGE.md))

## 6. CI

`.gitea/workflows/build.yml` runs on every push to `main` and `develop`:

| job | does |
|---|---|
| `build` | native build + `meson test` (installs `pyte`, `less`, `vim-tiny`, `debugpy` so the pty tests run); uploads `build/narval` |
| `sanitizers` | `-Db_sanitize=address,undefined`, `meson test`: any report fails |
| `build-windows` | MinGW cross build, `check_os_boundary.sh`; uploads `narval.exe` |

## 7. Releasing

1. Merge to `main`, plus any release notes.
2. `tools/release.sh 4.3.0` writes the version in `meson.build`, `src/base/define.h` (`NARVAL_VERSION`),
   `site/index.html` and the splash screen (`assets/narval.txt`), commits that as `version 4.3.0` and
   tags the commit `v4.3.0`. `--dry-run` shows the changes first. It works on whatever branch is checked out.
   It pushes nothing by itself: `git push origin BRANCH v4.3.0`, or pass `--push`.
3. The tag runs `.gitea/workflows/release-windows.yml`: the Windows zip (`narval.exe`, `narval-gui.exe` with
   its SDL3 DLLs, `install.ps1`, config, packages), `.deb` and `.rpm` for amd64 and arm64, and the source
   tarball. They are attached to the Release (a re-run replaces them), and the zip also goes to Gitea's
   generic package registry. A GitHub mirror builds the same files with `.github/workflows/release.yml`.
4. Needs the Actions secret `RELEASE_TOKEN` (and `PACKAGE_TOKEN`) when the automatic `GITEA_TOKEN` is refused.
5. Test packages locally first: `packaging/README.md`.
6. `site/` is published by `.github/workflows/pages.yml`.

## 8. Gotchas of the working tree

* The repo's own `.narval/` directory is a *project* config for developing narval with narval; it is
  untracked. `memory-at-launch.txt` is a stray output file. Keep them out of commits.
* The `narval.wiki/` folder is a **different git repository** inside this one (ignored). Commit docs there
  separately.
* `doc/` is gitignored (Doxygen output). Do not put hand-written docs in `doc/`: use `docs/`.
* Several local branches were ahead of `develop` when the files were split (phases 0 to 3 of
  [SPLIT-PLAN](SPLIT-PLAN.md)): `builtins.c`, `completion.c` and `buffer.c` no longer exist, `data.h` holds
  only `EditorConfig`, and `init.c` lost the Lisp implementation. A branch that touched them will not rebase
  cleanly; the move commits say where each function went (`git log --stat`, or `git blame -w -C -C`).
