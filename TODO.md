# TODO

One list for everything that's still open. Code comments that used to carry
a `TODO:` now point here (`TODO(TODO.md): …`) so the detail lives in one
place. Locations are given as file + function rather than line numbers, which
drift.

Legend: **[bug]** wrong behaviour today · **[debt]** works, but fragile or
incomplete · **[feature]** new capability.

---

## Daemon mode

`narval --daemon` / `narval -c` (src/daemon/daemon.c, src/daemon/daemon_client.c). What's
left after the first step:

- [ ] **[debt]** Prompts still nest on one stack: the other windows are
  served while a window waits in its `editorPrompt()`, but when a second
  window opens a prompt meanwhile, the first one's keys wait until the
  second prompt closes. Making the prompt a per-window state driven by the
  run loop (its ~35 callers continuing in a callback) would lift that.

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
  the session. LSP positions are UTF-16 code units for the server; the snippet code counts characters,
  as the rest of the LSP client does.
- [ ] **[feature]** The jump list records LSP jumps and the `*search*` / diagnostics / references lists'
  origin only. Searches, `editor-goto-line`, outline jumps and mouse clicks do not push; a package can
  call `(jump-push)` first. It is per window and not saved between sessions.
- [ ] **[debt]** CTRL-o moved from the outline package to the jump list: the outline is now `CTRL-x p O`
  (Markdown files keep CTRL-o for their headings, so `CTRL-x p o` is back there).

---

## Code structure

The split into libraries (docs/SPLIT-PLAN.md): phases 0 to 3 are done
(narval-base, narval-lisp, narval-term, the type headers, the big files cut
up). What's left:

- [ ] **[debt]** Phases 4 and 5 (the text model, the LSP client and the
  debugger client as libraries, and replacing the global `E`) are proposed,
  not started. The reason to do phase 4 first is measured: touching any
  type header still recompiles about 100 of 127 compile units, because
  `buffer.h` and `data.h` reach almost everything.
- [ ] **[debt]** meson.build lists the files of `base_lib`, `lisp_lib` and
  `term_lib` by hand, besides the folders they are in. A file added to
  src/base/ is checked by check_layers.sh at once, but is built only once
  it is listed there too.
- [ ] **[debt]** `utf8ReadFile()` is declared in src/core/file_io.h and
  defined in src/core/file_io.c (it ends the program through `die()` when memory
  runs out, so it cannot be in the base layer) but keeps its `utf8` name.
  Rename it to match where it lives.
