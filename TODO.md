# TODO

One list for everything that's still open. Code comments that used to carry
a `TODO:` now point here (`TODO(TODO.md): …`) so the detail lives in one
place. Locations are given as file + function rather than line numbers, which
drift.

Legend: **[bug]** wrong behaviour today · **[debt]** works, but fragile or
incomplete · **[feature]** new capability.

---

## Files and editing

- [ ] **[bug]** Saving changes more than what was edited: a file with no final newline gets one,
  and a CRLF file with a few LF lines comes out all CRLF (`fileWriteRows()`, src/core/file_io.c).
- [ ] **[bug]** Undoing back to the saved text still counts as modified: the marker stays and
  quitting warns.
- [ ] **[bug]** Saving into a folder that doesn't exist fails ("Can't save"), instead of offering to
  create it.
- [ ] **[bug]** Buffer search (`CTRL-s`) is case-sensitive and says nothing when there is no match
  (`bufferFind()`, src/buffer/buffer_find.c).
- [ ] **[bug]** `CTRL-x p c` is bound twice in config/init.lisp, so `lsp-call-hierarchy` has no key:
  `project-open-config` takes it.

---

## Not losing work

Autosave (src/core/autosave.c).

- [ ] **[bug]** Autosave copies are readable by other users (mode 644), whatever the file's own
  mode.
- [ ] **[debt]** Only the daemon catches a hang-up or SIGTERM, and nothing saves on a crash: closing
  the terminal of a plain `narval` can lose the last `AUTOSAVE-INTERVAL` (15) seconds of typing.

---

## Language servers

- [ ] **[bug]** The highlighted parameter in signature help takes the server's label offsets as
  bytes (`src/lsp/lsp_requests.c`): with a UTF-16 server and non-ASCII text in the signature, the
  highlight is shifted.

---

## Git

- [ ] **[debt]** Opening a file runs git in its repository. `core.fsmonitor` and external diff
  programs are turned off for that (`gitRun()`, src/buffer/buffer_git.c), but the repository's own
  filters (`filter.*.clean`) and hooks can still run: a downloaded folder with its own `.git` can
  run a program.

---

## Build, release and tests

- [ ] **[debt]** The GitHub release workflow (.github/workflows/release.yml) builds and publishes
  without running the tests.
- [ ] **[debt]** packaging/windows/build-zip.sh downloads the SDL releases without checking a
  checksum.
- [ ] **[debt]** The `pty-compile-errors` test fails when gcc prints more warnings than it expects.
- [ ] **[debt]** test/fuzz/fuzz_lsp.c crashes in its own harness on an edit to a second file (it has
  no pane or Lisp context), so it can't fuzz past that.

---

## Daemon mode

`narval --daemon` / `narval -c` (src/daemon/daemon.c, src/daemon/daemon_client.c). What's
left after the first step:

- [ ] **[debt]** Prompts still nest on one stack: the other windows are
  served while a window waits in its `editorPrompt()`, but when a second
  window opens a prompt meanwhile, the first one's keys wait until the
  second prompt closes. Making the prompt a per-window state driven by the
  run loop (its ~30 callers continuing in a callback) would lift that.

---

## Debugger

The Debug Adapter Protocol client (src/dap/dap.c, src/dap/debug_ui.c,
src/dap/breakpoints.c). What's left after the first step:

- [ ] **[debt]** Not tried yet with lldb-dap on Windows. gdb 15 on Linux,
  lldb-dap on macOS and debugpy (`runInTerminal` included) are covered by
  `tools/pty_tests.py`.

---

## Snippets and the jump list

Snippets (src/buffer/snippet.c) and the jump list (src/project/jumplist.c). What's left after the
first step:

- [ ] **[feature]** Snippet variable and placeholder transforms (`${1/re/fmt/}`, `${TM_FILENAME/.../}`)
  are parsed but ignored (they become an empty stop); `$CURRENT_YEAR`-style and `$CLIPBOARD`
  variables expand to nothing. A mirror (`$1` twice) gets the first stop's text once and is not kept
  in sync while it is edited.
- [ ] **[feature]** A snippet is only offered through LSP completions and `(snippet-insert ...)`:
  there is no snippet *library* (a prefix such as `for` expanding on TAB, per language, in a package).
- [ ] **[debt]** The tab stops follow edits made by typing, deleting and text edits (the undo recorder
  tells snippet.c), but an undo/redo, or anything that changes the text without being recorded, ends
  the session.
- [ ] **[feature]** The jump list records LSP jumps and the `*search*` / diagnostics / references lists'
  origin only. Searches, `editor-goto-line`, outline jumps and mouse clicks do not push; a package can
  call `(jump-push)` first. It is per window and not saved between sessions.

---

## Code structure

The split into libraries (docs/SPLIT-PLAN.md): phases 0 to 3 are done
(narval-base, narval-lisp, narval-term, the type headers, the big files cut
up). What's left:

- [ ] **[debt]** Phases 4 and 5 (the text model, the LSP client and the
  debugger client as libraries, and replacing the global `E`) are proposed,
  not started. The reason to do phase 4 first is measured: touching
  `buffer_types.h` or `data.h` still recompiles about 130 of 155 compile
  units, because they reach almost everything.
- [ ] **[debt]** meson.build lists the files of `base_lib`, `lisp_lib` and
  `term_lib` by hand, besides the folders they are in. A file added to
  src/base/ is checked by check_layers.sh at once, but is built only once
  it is listed there too.
- [ ] **[debt]** `utf8ReadFile()` is declared in src/core/file_io.h and
  defined in src/core/file_io.c (it ends the program through `die()` when memory
  runs out, so it cannot be in the base layer) but keeps its `utf8` name.
  Rename it to match where it lives.
- [ ] **[debt]** `utf8Printf()` and `utf8VaPrintf()` (src/base/utf8.c) are the
  same loop written twice: a fix can miss one.
- [ ] **[debt]** Very long functions, hard to change safely: `editorDrawPane()`
  (src/core/output.c, about 350 lines), `editorProcessKeypress()`
  (src/core/input.c, 250), `highlight_line()`
  (src/buffer/syntax_highlighter.c, 230).
