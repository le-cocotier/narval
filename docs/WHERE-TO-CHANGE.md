# Where to change what

Task-driven recipes. Each says which files to touch, in order, what to watch for, and how to test it.
File and function names are real; grep them. Wherever it says "docs" it means the wiki (the separate
`narval.wiki` repo) and, for user-visible features, the feature list in `README.md`.

Contents: [Lisp builtin](#1-add-a-lisp-builtin-a-command-packages-can-call) ·
[setting](#2-add-a-setting) · [key binding or prefix](#3-add-or-change-a-key-binding-or-a-prefix) ·
[hook event](#4-add-a-hook-event) · [language package](#5-add-a-language-or-a-package) ·
[popup or panel](#6-add-a-popup-a-panel-or-a-read-only-list-buffer) ·
[theme colour](#7-add-a-theme-colour-role) · [OS function](#8-add-an-os-function) ·
[LSP feature](#9-add-an-lsp-feature) · [debugger feature](#10-add-a-debugger-feature) ·
[drawing](#11-change-how-something-is-drawn) · [terminal escapes](#12-support-another-terminal-escape-sequence) ·
[keys](#13-add-a-key-or-a-modifier) · [per-window state](#14-add-per-window-state-daemon) ·
[tests](#15-add-a-test) · [packaging](#16-change-the-installers-or-packaging) ·
[source file](#17-add-a-source-file) ·
[quick index](#quick-index-i-want-to)

---

## 1. Add a Lisp builtin (a command packages can call)

1. **Write it** where the feature lives, in the `builtins_*.c` file for its topic: `builtins_core.c` (key
   bindings, hooks, macros, quit), `builtins_move.c` (cursor, search), `builtins_edit.c` (read or edit buffer
   text), `builtins_buffers.c` (buffers, panes, terminals, prompts), `builtins_lsp.c`, `builtins_system.c`
   (files, processes, strings, the log), `builtins_syntax.c` (theme, syntax rules), `builtins_debug.c`
   (debugger), or the owning module (`project.c` and `status_bar.c` keep theirs next to the code).

   ```c
   Lisp l_myThing(Lisp args, LispError *e, LispContext ctx) {
     const char *name;
     if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
       *e = LISP_ERROR_ARG_TYPE;       // reported with file:line, the editor goes on
       return lisp_null();
     }
     name = lisp_string(lisp_car(args));
     ...
     return lisp_make_bool(1);          // or lisp_make_int, lisp_make_string2(text, ctx), lists with lisp_cons
   }
   ```

   Declarations at the top of the function (house rule, enforced by `-Wdeclaration-after-statement`).
2. **Declare** it in `src/builtins/builtins.h` if another file needs it (or keep it `static`).
3. **Register** it: `registerBuiltin("my-thing", l_myThing);` in the register function at the bottom of the
   same file (`builtinsXxxRegisterBuiltins()`, which `initBuiltins()` in `src/core/init.c` calls; kebab-case,
   `?` suffix for predicates). A module with its own register function (`project.c`) takes it there.
4. **Do not keep a `Lisp` value in C past the end of the call** unless you add it to `visitRoots()` in
   `src/core/lisp_gc.c`. The collector moves objects; see [ARCHITECTURE §6](ARCHITECTURE.md#6-the-lisp-layer).
5. **Edit buffer text only through the buffer primitives** (`bufferApplyTextEdit`, `bufferInsertText`...),
   never by writing into `Row`s: undo, LSP sync, breakpoints and highlighting depend on it.
6. **Docs:** add the builtin to the wiki's `Builtins.md` in the right section.
7. **Bind it** if it is a command: see §3. M-x finds any function in the global environment by name, so a
   builtin is runnable without a key.
8. **Test:** pure logic → a unit test in `test/`; anything about what the user sees → a pty test in
   `tools/pty_tests.py` (§15). A Lisp-level behaviour can also be tested by evaluating forms
   (`test_lisp_lib.c` shows `checkEval`).

If the function is needed from C *and* Lisp, write the C function first and make the builtin a thin
wrapper (`l_` prefix), as `l_editorSave` wraps the real save.

## 2. Add a setting

A setting is a Lisp `(define NAME value)` that C reads into `E.constantes`.

1. Add the field to `struct const_t` in `src/core/config_types.h`.
2. Add one entry to `s_settings[]` in `src/core/settings.c`: name, `SETTING_BOOL` or `SETTING_INT`, default,
   minimum, `&E.constantes.FIELD`, one-sentence doc. That single entry gives you `describe-variable`, the
   `*settings*` list, validation (a wrong type or out-of-range value reports itself and takes the default)
   and the per-project template.
3. Use it: `E.constantes.FIELD`.
4. Document it in `config/init.lisp` as a commented example above the other settings, and in the wiki's
   `Config.md`.
5. **Per-project override is free**: `settingsRead` takes any environment, so a project's
   `.narval/init.lisp` can `(define NAME ...)`.
6. Add the name to `test/test_settings.c`'s expectations (the previous commit that added a setting did).

## 3. Add or change a key binding, or a prefix

* **Default bindings** are `(map-key "KEY" command "prefix" ["ext" or '("ext" ...)])` lines in
  `config/init.lisp`. `command` is a function symbol (`editor-save`) or a quoted call
  (`'(move-cursor "up")`). A binding with an extension list wins over a global one for those files.
* Key names: `CTRL-x`, `ALT-x`, `ENTER`, `TAB`, `BACKSPACE`, `ARROW-UP`, `PAGE-DOWN`, `F5`, `WHEEL-UP`,
  `MOUSE-LEFT`, `MOUSE-DRAG`, with modifiers in the order `CTRL-ALT-SHIFT-SUPER-` (`CTRL-ALT-k`, `SHIFT-TAB`, `SUPER-s`). `CTRL-x h k`
  (`describe-key`) tells you what a key is called.
* **Prefixes** (`(add-prefix "name" [sticky])`) must exist **before** any `map-key` uses them. Ids 0–3 are
  reserved by `initEditor`: `no-prefix` = 0, `search` = 1, `*` = 2 (global), `memory` = 3. C code assumes
  `E.prefix_state = 0` means no prefix. Create a prefix in C only if C itself must switch to it.
  A **sticky** prefix survives a command (use it for list-like buffers where arrows keep working).
* A buffer that needs its own keymap sets `buffer.focus_prefix` (`editor-scratch-set-prefix` from Lisp).
* The which-key panel and `describe-key` pick the binding up automatically. Document it in the wiki's
  `Config.md` "Default key-binds" table.
* If you move a default binding, remember `packages/*/init.lisp` and the **emergency bindings**
  (`EMERGENCY_BINDINGS` in `init.c`).

## 4. Add a hook event

1. Call `runHooks("my-event", args)` at the C site. `args` is an already-evaluated Lisp list
   (`lisp_cons(lisp_make_string2(...), lisp_null(), E.ctx)`). A hook that errors is logged and swallowed.
2. Remember it can fire while Lisp is running; do not assume the stack is empty.
3. Document the name and its arguments in the comment block in `src/builtins/builtins.h` **and** the HOOKS
   comment in `config/init.lisp`, and in the wiki's `Builtins.md` (`add-hook`).
4. Existing events are listed in [ARCHITECTURE §6](ARCHITECTURE.md#6-the-lisp-layer).

## 5. Add a language, or a package

A package is a directory with two files; copy a small one (`packages/python`).

```
packages/mylang/package.lisp   (define-package "mylang" (description "...") [(version "1.0")] [(requires ("narval" "4.0") ("c"))])
packages/mylang/init.lisp
```

`init.lisp` typically does, in this order:

```lisp
(lsp-server "ml" "mylang" "mylang-lsp" "--stdio")                 ; ext, language id, command, args
(lsp-server-install "mylang-lsp" "any" "npm install -g mylang-lsp")  ; offered when it isn't on PATH
(dap-adapter "ml" "mylang-dap")                                    ; optional debugger
(syntax-define-language "ml" "//" "/*" "*/" "\"")                  ; ext, line comment, block open/close, quotes
(syntax-add-keyword "ml" "fn") (syntax-add-type "ml" "int")
(map-key "CTRL-d" mylang-toggle-comment "no-prefix" "ml")           ; scoped to the extension
```

* Name internal helpers `mylang--helper` (double dash) to avoid collisions.
* Add a commented `;; (add-package "mylang")` line to `config/init.lisp`, a row to the bundled-packages
  table in the wiki's `Config.md`/`Packages.md`, and the README's language list.
* Bundled packages are installed by `install.sh` (copied, or symlinked with `--dev`) and by
  `meson install` (`install_subdir('packages', ...)`); nothing to register in the build.
* Only the **package manager** knows how to fetch packages from git. A package outside the repo is
  declared with `(use-package "name" "url" "tag")` in `personal-config`.
* Syntax highlighting has **no built-in language**: the colours come from Lisp. The bundled ones are all
  in `packages/syntax`, loaded by default and by every language package (`(requires ... ("syntax"))` in its
  `package.lisp`); it has no server and no keys. A language with neither has no colour.

## 6. Add a popup, a panel, or a read-only list buffer

Pick the lightest option that fits:

1. **A read-only list buffer** (like `*search*`, `*debug*`, `*packages*`): from Lisp,
   `editor-scratch-open` + `editor-scratch-set-lines` + `editor-scratch-set-prefix` and a keymap with
   `(add-prefix "my-view" #t)`. From C, create an `EXPLORER_BUFF` and set `focus_prefix` (copy
   `project_search.c`). No drawing code needed: it is an ordinary buffer.
2. **A picker** where the user chooses one of N things: `(editor-list-popup title items on-select on-cancel
   [filterable])` from Lisp (`list_popup.c`).
3. **A prompt**: `(editor-prompt "Label: ")` from Lisp or `editorPrompt` from C.
4. **A new modal C popup** (last resort): state in its own struct (not a loose global) in `popup_types.h` (and a field for it in `EditorConfig`, `data.h`);
   a `...Draw(struct abuf *)` called from `editorRefreshScreen()` in `output.c`; a `...HandleKey(key)`
   called **early** in `editorProcessKeypress()` in `input.c` (modal popups come before key bindings);
   styling from `popup_ui.c` so it follows the theme. If it holds Lisp values: report them in
   `lisp_gc.c`; if it is per window: make it daemon-aware (§14).

## 7. Add a theme colour role

1. Add a `char *` field to `Theme` in `src/core/config_types.h` (`THEME_COLOR_COUNT` and the free-loop in
   `deInitEditor` follow by themselves, because `Theme` is nothing but `char*` fields).
2. Give it a fallback in `themeSetDefaults()` (`init.c`).
3. Add the role name to `THEME_ROLES[]` **and** a line to `themeSlot()` in `builtins_syntax.c`.
4. Set it in **all six** `packages/theme-*/init.lisp`, otherwise a theme switch leaves a stale colour.
5. Use it in drawing. Document the role in the wiki's `Config.md` themes section.

## 8. Add an OS function

Anything that needs a platform call goes **behind `src/os/os.h`**.

1. Declare it in `src/os/os.h` with a comment saying what it promises on every platform
   (UTF-8 strings, `/` paths, galloc'd returns).
2. Implement it in **both** `src/os/os_posix.c` and `src/os/os_win32.c`.
3. Test its promise in `test/test_os.c`.
4. Run `tools/check_os_boundary.sh` and `tools/check_galloc.sh` (they are part of `meson test`).
5. Cross-build for Windows (`meson setup --cross-file cross/mingw-w64.ini build-windows`). The CI
   Windows job only compiles; the Windows tests need Wine on an x86_64 machine (see
   [WORKFLOW.md](WORKFLOW.md)).

## 9. Add an LSP feature

1. **Request/response** in `src/lsp/lsp_requests.c` (or `lsp_symbols.c` if it is about the document's structure; what the files share is in `lsp_internal.h`, the public API in `completion.h`): a `lspRequestXxx(lsp, buf, line, col)` that builds the
   JSON with cJSON and registers a callback in the client's `pending[]` (copy `lspRequestHover`).
   Positions go through the client's encoding (`utf8_positions` vs UTF-16).
2. **Capability checks** from the `initialize` response (parsed in `lspHandleMessage`'s init path, `lsp_client.c`).
3. **Present the result:** a popup (`E.lsp_info`), the `*search*` list (references, symbols), a jump
   (`lspGotoLocation`), or decorations on the buffer (`lsp_symbols`, `lsp_hints`, drawn in `output.c`).
4. **Expose it** as a builtin (`lspXxx` in `builtins_lsp.c`, registered at the bottom of that file) and bind a key in
   `config/init.lisp` (the `CTRL-x p` project/LSP prefix is where most live).
5. **Tests:** feed a canned response through `lspFeed` with a stub client (see `test_lsp_symbols.c`,
   `test_lsp_completion.c`). If you parse bytes from a server, add a corpus file under
   `test/fuzz/corpus/lsp/`.
6. Docs: wiki `Features.md` (LSP) and `Builtins.md` (LSP).

## 10. Add a debugger feature

* A DAP request or event: `src/dap/dap.c` (`DapHandler` callbacks matched by `seq`). Carry the **generation**
  in any request whose answer fills state that can be discarded.
* Something the user sees: `src/dap/debug_ui.c` (panel rows, gutter, inline values) and `debugUiRefresh()`.
* A Lisp command: `src/builtins/builtins_debug.c`, register at the bottom of that file, bind under the `debug` prefix.
* Breakpoint metadata: `src/dap/breakpoints.c` (and `breakpointsSave/Load` if it must persist).
* An adapter: `(dap-adapter ...)` in the language package.
* Tests: `test_dap.c` (feed JSON with `dapFeed`) and a pty test if a real adapter can run in CI
  (`tools/pty_tests.py`, which skips when the debugger isn't installed).

## 11. Change how something is drawn

| you want to change | edit |
|---|---|
| text rows, gutter, selection, inline decorations | `editorDrawPane` in `output.c` |
| scrolling, gutter width | `editorScroll`, `editorGutterWidth` in `output.c` |
| status bar | `status_bar.c` (segments) |
| popups' look | `popup_ui.c` (`popupStyleInit`) and the popup's own `Draw` |
| terminal pane contents | `term_render.c` (rows → SGR), `ansi_parser.c` (what's stored, on a `TermScreen`) |
| colours of the theme | theme packages, `themeSetDefaults` |
| what's written to the terminal each frame | `screen_diff.c` |
| something only the **window** can do better (shadows, glide, box drawing, fonts) | `src/gui/*` |

Draw into the frame's `abuf` with ANSI sequences and it appears in the terminal, the daemon windows and
the GUI. Check your change in `narval-gui` too (`test_gui.c` can read a cell's pixel colour).

## 12. Support another terminal escape sequence

(For the terminal *panes*, i.e. programs running inside narval.) `src/term/ansi_parser.c`, state machine
`TermParserState`; add a test in `test/test_ansi_parser.c`; if it changes how bytes are consumed, add a
corpus file for `fuzz_ansi_parser`. A full-screen program behaviour is best locked in with a pty test
(`less`, `vim`).

## 13. Add a key or a modifier

* A new key code: `src/base/define.h`, the reader `readUtf8Char` in `src/core/key_reader.c`, names in
  `keyToString` / `plainKeyFromName` (`src/core/terminal.c`), `keyEscapeSequence` (the bytes a terminal pane's
  program receives), `keyFallback` (what an unbound one acts as).
* GUI: `guiKeyBytes` / `specialKey` in `src/gui/gui_sdl.c`. Windows console: the key-event translation in
  `src/os/os_win32.c`.
* Tests: `test/test_keys.c`, pty tests `modified-keys`, `terminal-modified-keys`.

## 14. Add per-window state (daemon)

If a new piece of state in `E` should differ per window (a popup, a prompt flag, a layout, a counter),
it **must** be added to `ClientView` in `src/daemon/daemon.c` and handled in `viewSave`, `viewLoad`, `viewFree`.
If it holds a `Lisp`, also `daemonVisitLispRoots`. Test with a pty `daemon-*` test with two windows.

## 15. Add a test

| kind | how |
|---|---|
| **unit** | `test/test_<name>.c` with `#include "test.h"`, `testInit()`, `CHECK`, `CHECK_INT`, `CHECK_STR`, `return testDone();`; add `'<name>'` to the `foreach` list in `meson.build` (it is linked against `narval-core`). `testBufferFromText("a\nb")` builds a buffer |
| **end to end** | a function in `tools/pty_tests.py` using `Narval(...)` from `pty_harness.py` (`ed.keys(...)`, `ed.wait_for("text")`, `ed.text()`), plus a `('name', func)` entry in `TESTS`. Meson creates one test per entry automatically (`pty-<name>`) |
| **fuzz** | `test/fuzz/fuzz_<name>.c`; corpus in `test/fuzz/corpus/<name>/`; add to the `foreach` at the end of `meson.build` |
| **shell** | `test/*.sh` for things that need a real checkout or install (`test_packages.sh`, `test_installed.sh`) |

See [WORKFLOW.md](WORKFLOW.md) for how to run one test or a whole suite.

## 16. Change the installers or packaging

`install.sh` and `install.ps1` are separate, parallel scripts; change both. `meson install` rules are at
the end of the editor section of `meson.build`. Linux packages: `packaging/linux/build-packages.sh`;
Windows zip: `packaging/windows/build-zip.sh`; macOS: `packaging/macos/make-app.sh`; CI release
workflows are `.gitea/workflows/release-windows.yml` and `.github/workflows/release.yml`.
`packaging/README.md` explains how to test the packages locally.

## 17. Add a source file

1. **Pick the folder** by what the code is about ([SOURCE-MAP](SOURCE-MAP.md#the-folders-and-the-libraries)): the
   text model in `src/buffer/`, a popup or pane in `src/ui/`, a Lisp builtin in `src/builtins/`, an LSP feature in
   `src/lsp/`, and so on. Put its header beside it, in the same folder; there is no `include/` folder.
2. **Include project headers from the source root**: `#include "base/utf8.h"`, never `"../base/utf8.h"`.
3. **List it in `meson.build`**: in `src_files` (the editor), or in `base_lib` / `term_lib` / `lisp_lib` if the
   folder is one of those libraries.
4. **If the folder is `base/`, `lisp/` or `term/`**, it is checked on its own: it may include only the headers of
   its own folder and the ones below it (`os/`, `base/`), and may not use `E`. `tools/check_layers.sh` and the
   `link-*` tests say what is wrong. If it needs the editor's state, it belongs in the editor, not in a library.
5. A new type goes in a `*_types.h` header of its topic, not in `core/data.h`, which holds `EditorConfig` only.

---

## Quick index: "I want to…"

| I want to… | go to |
|---|---|
| make a key do something else | `config/init.lisp` (`map-key`), §3 |
| add a command | §1 then §3 |
| change what happens on every key press | `editorProcessKeypress` in `input.c` (rarely the right place) |
| change what is typed or inserted | `bufferInsertChar` in `buffer.c` (or `buffer_edit.c`); auto-indent is in `enter-and-tab` in `config/init.lisp` |
| change undo behaviour | `undoRecord` and `bufferUndo/Redo` in `buffer_undo.c`, `UndoKind` in `buffer_types.h` |
| change saving or the "file changed on disk" logic | `file_io.c` |
| change how the cursor moves | `editorMoveCursor` (`input.c`), `moveCursor` (`builtins_move.c`) |
| change split behaviour | `split_screen.c` |
| add a status-bar segment | `status_bar.c` or `(status-bar-add-segment ...)` from Lisp |
| change completion ranking | `lspParseCompletion` in `lsp_ui.c` |
| change when the server is told about edits | `lspSyncDebounceTick` in `lsp_client.c`, `LSP_SYNC_DEBOUNCE_MS` in `define.h` |
| change the compile command clangd gets for a file | `compileCommandJson` and `compileDbFind` in `lsp_compile.c` |
| change the M-x matching | `whichKeyCommandPick` in `which_key.c` |
| change project detection | `hasMarker`, `project-add-marker` in `project.c` |
| change what counts as an error location in build output | `compile_parse.c` (and its test, `test/test_compile.c`) |
| change how the build runner shows or follows output | `compile.c`; the keys and task detection are in `packages/compile/init.lisp` |
| change how packages load | `loadPackage` in `packages.c` |
| change how the config is read or reloaded | `config_load.c`, `editorReloadConfig` in `init.c` |
| make narval-gui look different | `src/gui/` |
| make a log line appear | `logInfo(...)` (shown in `CTRL-x h l`) |
| find a memory leak | debug build + `CTRL-x m`, or the sanitizer build ([WORKFLOW](WORKFLOW.md)) |
