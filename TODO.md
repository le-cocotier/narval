# TODO

One list for everything that's still open. Code comments that used to carry
a `TODO:` now point here (`TODO(TODO.md): …`) so the detail lives in one
place. Locations are given as file + function rather than line numbers, which
drift.

Legend: **[bug]** wrong behaviour today · **[debt]** works, but fragile or
incomplete · **[feature]** new capability.

---

## Daemon mode

`narval --daemon` / `narval -c` (src/daemon.c, src/daemon_client.c). What's
left after the first step:

- [ ] **[debt]** Prompts still nest on one stack: the other windows are
  served while a window waits in its `editorPrompt()`, but when a second
  window opens a prompt meanwhile, the first one's keys wait until the
  second prompt closes. Making the prompt a per-window state driven by the
  run loop (its ~35 callers continuing in a callback) would lift that.

---

## Debugger

The Debug Adapter Protocol client (src/dap.c, src/debug_ui.c,
src/breakpoints.c). What's left after the first step:

- [ ] **[debt]** Not tried yet with lldb-dap on Windows. gdb 15 on Linux,
  lldb-dap on macOS and debugpy (`runInTerminal` included) are covered by
  `tools/pty_tests.py`.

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
- [ ] **[debt]** tools/check_layers.sh names each library's files by hand
  (`BASE_FILES`, `LISP_FILES`, `TERM_FILES`), and meson.build names them
  again. A new file of a lower layer that is in neither list is not
  checked; deriving the lists from meson.build would close that.
- [ ] **[debt]** `utf8ReadFile()` is declared in include/file_io.h and
  defined in src/file_io.c (it ends the program through `die()` when memory
  runs out, so it cannot be in the base layer) but keeps its `utf8` name.
  Rename it to match where it lives.
