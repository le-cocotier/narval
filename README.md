# Narval

**A terminal text editor written in C and configured in Lisp.** Language servers, a
debugger, git, a package manager and terminal panes, in one small binary that runs the same
on Linux, macOS and Windows.

[Website](https://le-cocotier.github.io/narval/) ·
[Wiki](https://git.giorgio-nas.fr/arthur/narval/wiki) ·
[Releases](https://git.giorgio-nas.fr/arthur/narval/releases) ·
[GitHub mirror](https://github.com/le-cocotier/narval)

> **Narval was called Beluga** (up to v3.5). Nothing to do by hand: on its first start
> narval moves `~/.beluga` to `~/.narval`, the old `BELUGA_*` environment variables
> and the `beluga-version` / `beluga-directory` Lisp functions still work, and a
> project's `.beluga/init.lisp` is still read. The installers replace an installed `beluga`.

<!-- TODO: a screenshot or GIF of an editing session (LSP completion, the *debug* panel),
     saved as docs/screenshot.png (not assets/, which is installed with the editor), then:
![Narval editing C, with LSP completion and the debugger panel](docs/screenshot.png)
-->

## Features

- **Configured in Lisp.** `~/.narval/config/init.lisp` is a program: settings, key bindings,
  hooks and whole packages are Lisp. Errors in it are reported with file and line, and the rest
  still loads.
- **Word completion**: the words of the open files and of the whole project (read in the
  background) complete a name with or without a language server. Project search (`CTRL-x s`)
  runs in the background, finds files git doesn't track yet, ignores case unless the pattern has
  a capital, says when it stopped at a limit, and `CTRL-x S` searches the whole word under the cursor.
- **Language servers (LSP)**: completion, signature help, go to definition, find references,
  diagnostics inline and as a list, document outline, project-wide symbols, inlay hints, sticky
  scroll and breadcrumbs. The other uses of the word under the cursor are highlighted (assignments
  in another colour), and names are coloured by what the server says they are (function,
  parameter, field, macro; deprecated ones struck through) over the syntax highlighter's colours.
  One server per language, side by side; narval offers to install a missing one. Completions with
  arguments insert as **snippets** (TAB walks the placeholders), and **ALT-a / ALT-z** go back and
  forward through where definition, references and symbol jumps started.
- **Code folding** in any language, with or without a server: `CTRL-x TAB` folds the block under the
  cursor, `CTRL-x / a` the whole file.
- **Debugger (DAP)**: gdb, lldb-dap, debugpy or any Debug Adapter Protocol server.
  Breakpoints in the gutter that follow your edits, conditions, hit counts, logpoints, watches,
  inline variable values.
- **git**: status, hunk staging, commits, push and pull, log and branches, colored diffs.
- **Package manager**: `use-package` with versions, a lockfile and dependencies.
- **Build and task runner**: `CTRL-x C c` runs a build, a test run or any command in a pane below, for
  any language; errors are coloured and `CTRL-x n` / `N` (or ENTER) jump to them. Tasks come from
  make, meson, cmake, cargo, go, npm and pytest, or from the project's config.
- **Projects**: per-project config (compile flags for clangd included), project search, query-replace across a project, a file finder.
- **Daemon mode**: several terminal windows on one editor, a project per window.
- **Terminal panes** that run full-screen programs, keyboard macros, mouse support, autosave and
  crash recovery, `describe-key` and friends.
- **Native everywhere**: plain C99, no dependencies beyond the C library. Windows 10/11 runs it
  in Windows Terminal without WSL.

## Install

### Windows

Download `narval-<version>-windows-x64.zip` from the
[Releases](https://git.giorgio-nas.fr/arthur/narval/releases) page (or the
[GitHub mirror's](https://github.com/le-cocotier/narval/releases/latest)), unzip it and run
`install.ps1` in it (right-click → *Run with PowerShell*). `README.txt` in the zip has the
details.

### Debian, Ubuntu, Fedora and openSUSE

Every release has a `.deb` and an `.rpm` for x86_64 and for ARM (64-bit, e.g. Raspberry Pi 4/5,
Apple Silicon VMs, AWS Graviton). Download the file for your system from the
**[latest release](https://github.com/le-cocotier/narval/releases/latest)**
(the GitHub mirror of this repository, which holds every Linux package and the source tarball):

| System                     | CPU                          | File                                  |
|----------------------------|------------------------------|---------------------------------------|
| Debian, Ubuntu             | x86_64 (`amd64`)             | `narval_<version>_amd64.deb`          |
| Debian, Ubuntu             | ARM 64-bit (`arm64`)         | `narval_<version>_arm64.deb`          |
| Fedora, RHEL, openSUSE     | x86_64                       | `narval-<version>-1.x86_64.rpm`       |
| Fedora, RHEL, openSUSE     | ARM 64-bit (`aarch64`)       | `narval-<version>-1.aarch64.rpm`      |

(`uname -m` prints `x86_64` or `aarch64`.) Then install it:

```sh
sudo apt install ./narval_<version>_amd64.deb          # Debian, Ubuntu (arm64: the _arm64.deb)
sudo dnf install ./narval-<version>-1.x86_64.rpm       # Fedora, RHEL (aarch64: the .aarch64.rpm)
sudo zypper install ./narval-<version>-1.x86_64.rpm    # openSUSE
```

The Windows zip is on the [Gitea releases](https://git.giorgio-nas.fr/arthur/narval/releases)
page, and on the GitHub one too.

On macOS (11 or later, Apple Silicon and Intel), each release has two files, neither of which
needs anything installed first:

- `Narval-<version>-macos-universal.dmg`: the window app. Open it and drag *Narval* to
  *Applications*.
- `narval-<version>-macos-universal.tar.gz`: the terminal `narval`. Unpack it anywhere, keeping
  `bin/` and `share/` together, and link `bin/narval` into your `PATH`.

They aren't notarized by Apple, so macOS blocks a downloaded copy the first time: allow it in
System Settings > Privacy & Security > *Open Anyway*.

On other systems (other distributions, 32-bit ARM), build from source.

### From source

You need **meson**, **ninja** and a **C compiler**. The install script builds narval, installs it
to `/usr/local/bin` and sets up `~/.narval`, offering to install anything missing with your
package manager (Homebrew, apt, dnf, pacman, zypper or apk):

```sh
git clone https://git.giorgio-nas.fr/arthur/narval.git && cd narval && ./install.sh
```

- `./install.sh --help` lists its options (install location, non-interactive mode, skipping
  packages, debug builds, ...).
- `./install.sh --update` pulls the latest version of your clone and installs it.
- `./install.sh --uninstall` removes the binary but keeps your config and packages in
  `~/.narval`; add `--purge` to delete those too.

Or by hand: `meson setup build && meson compile -C build` gives `build/narval`, and
`meson install -C build` installs it with its default config and packages (in
`<prefix>/share/narval`), like the packages above do.

On Windows, from PowerShell in a clone: `powershell -ExecutionPolicy Bypass -File .\install.ps1`.
It is the Windows counterpart of `install.sh` (`Get-Help .\install.ps1 -Detailed` lists its
options) and offers to install what's missing with `winget`: [Meson](https://mesonbuild.com)
(Ninja included) and MinGW-w64 gcc ([WinLibs](https://winlibs.com); MSYS2's UCRT64 gcc works
too; MSVC isn't supported). Already have a `narval.exe`, e.g. from CI?
`.\install.ps1 -Binary path\to\narval.exe` installs it without compiling anything.

### Your configuration

Whichever way you install it, the first start sets up `~/.narval` (`%USERPROFILE%\.narval` on
Windows; `NARVAL_HOME` moves it). Put your own settings in
`~/.narval/packages/personal-config/init.lisp`: it is created once and never touched by updates.
With a package manager, the bundled packages stay in the install and upgrade with narval; a copy
of one in `~/.narval/packages/` takes precedence.

After an edit, `CTRL-x c r` (`config-reload`) loads the config again without restarting. What
the old config set up is forgotten first (definitions, key bindings, hooks, the theme, language
server and syntax registrations, the status bar layout, the loaded packages), so a line you took
out stops having an effect too; open files, panes, terminals and running language servers stay.
Mistakes are reported in `*config-errors*` as at startup. A hook on `"config-reloaded"` runs
after each reload. An error in the code a key or a hook runs is shown in the status bar.

If the config is in the way, `narval --no-config [file]` starts without reading it: arrows, typing,
`CTRL-x CTRL-s`, `CTRL-x CTRL-c`, `CTRL-x f` and `ALT-x` work, `CTRL-x c` opens `init.lisp`, and
`CTRL-x r` loads it again once it is mended.

## Getting started

```sh
narval path/to/file
```

| keybind       | command                                         |
|---------------|-------------------------------------------------|
| Ctrl-x Ctrl-s | save                                            |
| Ctrl-x Ctrl-c | quit                                            |
| Ctrl-x f      | open a file                                     |
| Ctrl-x h k    | what does this key do?                          |
| Ctrl-x h b    | every key binding                               |
| Ctrl-x h l    | the debug log, from the start (`*debug-log*`)   |
| Ctrl-x c s    | every setting, with its default                 |
| Ctrl-x c l    | the packages                                    |

After a prefix like Ctrl-x, pause and the keys available under it appear at the bottom of the
screen.

When something doesn't work (a package that won't load, a language server that won't start),
`Ctrl-x h l` (`M-x debug-log`) shows everything narval logged since it started: the config and
each package as they load, with timings, config errors, language servers and debug adapters
starting and stopping, daemon windows, every status bar message. It keeps following new lines
while the cursor is on the last one. Inside it, `l` shows less detail (debug, info, warn,
error), `c` clears it, `a`/`z` go to the top and back to the end, `q` closes it. From Lisp,
`(debug-log "warn")` opens it at a level, and `(log-message "text" "info")` adds a line.
Debug builds also write every line to `~/.narval/debug.log`.

## Language servers

Each language package (`c`, `python`, `rust`, ...) names its server. The first time you open a
file of that language, narval asks whether to start it. When the server isn't installed, it
offers to install it first, with the command the package registers for your system (for
example `npm install -g pyright`, or `sudo apt-get install -y clangd`). The install runs in a
terminal pane, `*lsp-install*`, where you can type a sudo password. Once it ends and the server
is on PATH, narval asks to start it. To use your own install command, put it in personal-config:

```lisp
(lsp-server-install "pyright-langserver" "any" "pipx install pyright")
```

The os is `"linux"`, `"darwin"`, `"windows"`, `"unix"` (everything but Windows) or `"any"`.

**Compile flags for clangd** are project settings, with no `.clangd` to write:

```lisp
;; <project>/.narval/init.lisp        CTRL-x p c opens it, CTRL-x p t (re)loads it
(define COMPILE-FLAGS "-Iinclude -DDEBUG -std=c11")
(define COMPILE-COMMANDS "out/debug")
```

- `COMPILE-FLAGS`: the flags, as on a command line, or a list with one string per argument.
  Relative include paths start at the project's root. A first word that isn't a flag is the
  compiler (`"arm-none-eabi-gcc -mthumb ..."`). In a project without a `compile_commands.json`
  every C and C++ file gets them; with one, they are added to its commands.
- `COMPILE-COMMANDS`: the directory (or file) of a `compile_commands.json` clangd doesn't find by
  itself. It is only needed when that is neither the project's root nor its `build/`, or for a cross
  compiler (below). The file is read again whenever it changes.

For a large project (STM32 with HAL and CMSIS, say) don't list the include directories by hand:
the build knows them. CMake writes them in `compile_commands.json` with
`CMAKE_EXPORT_COMPILE_COMMANDS` (STM32CubeMX's CMake projects do), and `bear -- make` does it for a
Makefile. Then `COMPILE-COMMANDS` is the only line needed. When the compiler is a cross gcc
(`arm-none-eabi-gcc`) narval asks it where its own headers are (newlib, libstdc++) and leaves out
the options clangd doesn't know, so set it for a cross build even when the file is at the root:
`(define COMPILE-COMMANDS ".")`. With the `stm32` package, `CTRL-x E c` does all of it, then
`CTRL-x p t` loads it.

Both apply while clangd runs, as soon as the config is loaded, and nothing is written in the
project. The command that *builds* the project is a setting too: `compile-command`, which
`CTRL-x C c` offers.


## narval-gui: narval in its own window

`narval-gui [file]` is the same editor in a native window on macOS, Linux and Windows: same
commands, key bindings, config, themes and packages, drawn with a real font instead of a
terminal's. It is built next to `narval` when [SDL3](https://libsdl.org) and SDL3_ttf are found:

```sh
brew install sdl3 sdl3_ttf                 # macOS
sudo apt install libsdl3-dev libsdl3-ttf-dev   # recent Debian/Ubuntu (else build SDL3 from source)
pacman -S mingw-w64-ucrt-x86_64-sdl3 mingw-w64-ucrt-x86_64-sdl3-ttf   # MSYS2
meson setup build && meson compile -C build   # build/narval and build/narval-gui
```

`-Dgui=enabled` makes a missing SDL3 an error, `-Dgui=disabled` skips the window. The terminal
`narval` never depends on SDL.

`./install.sh` installs it as an app, offering to install SDL3 first (`--no-gui` skips it):

- **macOS:** `Narval.app` in `/Applications` (`~/Applications` if that isn't writable), so
  Spotlight, Launchpad and the Dock find it, and Finder's *Open With* lists it. Started from
  there, it takes the `PATH` your login shell sets up (Homebrew's language servers, git, ...)
  and starts in your home folder. `packaging/macos/make-app.sh` builds the app on its own.
- **Linux:** a launcher entry (`~/.local/share/applications/dev.narval.editor.desktop`) and
  its icon, for GNOME's, KDE's and other desktops' app search and menus. `meson install`
  installs the same entry system-wide.
- **Windows:** `install.ps1` copies `narval-gui.exe` and the DLLs it needs next to `narval.exe`
  and adds *Narval* to the Start menu, where Windows search finds it.

Files dropped on the window open in the active pane.

The window draws what a terminal only approximates: pane dividers, popup borders and the git
gutter as unbroken lines (box drawing and block characters are drawn, not taken from the font),
popups with rounded corners and a soft shadow, a little space between lines, margins in the
colours of the cells beside them, and a cursor that glides to where it jumps. On macOS and
Windows 11 the title bar takes the theme's background.

Every key narval can name reaches it in the window, with any mix of Ctrl, Alt and Shift, even
the ones most terminals can't send: `CTRL-1`, `CTRL-.`, `CTRL-SHIFT-a`, `CTRL-ALT-i` (not
`ALT-TAB`), `ALT-[`, `ALT-ENTER`, `SHIFT-SPACE` (`test/test_gui.c` presses all of them). On a Mac
both Option keys are Alt/Meta (`ALT-x` is M-x); one nothing is bound to types its character
(Option+( is `{` on a French layout, Option+e starts an é). Elsewhere the left Alt is Alt/Meta and
the right one types characters (AltGr).

Command on a Mac (the Windows key, Super on Linux) is a modifier of its own, `SUPER-` in
`init.lisp`: `(map-key "SUPER-s" editor-save "no-prefix")`. No `SUPER-` key is bound by default.
Unbound, Cmd+V pastes the clipboard as it is, as a paste in a terminal does (nothing is indented or
closed on the way, and one undo removes it); Cmd+Q, Cmd+W (Mac) and the close button do what
`CTRL-x CTRL-c` does, unsaved-changes warning included; the other combinations do nothing. The
system keeps some for itself (Cmd+Tab, Cmd+Space, most Win+ and Super+ shortcuts), and Cmd+H,
Cmd+Option+H, Cmd+M and Ctrl+Cmd+F still hide, minimize or go full screen, so don't bind those.

In a terminal, Cmd stays with the terminal unless you tell it to send the key, as kitty's
`CSI u` (`ESC [ <character code> ; 9 u`; Cmd+s is `ESC [ 115;9u`). In Ghostty that is
`keybind = cmd+s=csi:115;9u`; in iTerm2, a "Send Escape Sequence" key mapping of `[115;9u`;
any terminal that can map a key to a sequence can do the same. For an arrow or F-key use 17
instead of 9 (`ESC [ 1;17D` is Cmd+Left).

The mouse wheel and clicks work as in a terminal with `MOUSE` on (drag to select, double-click a word,
triple-click a line, Shift+click to extend), and the wheel scrolls the way the
system is set to (macOS's natural scrolling included; `MOUSE-REVERSE-SCROLL` turns it around). `GUI-FONT-SIZE` and `GUI-FONT` in
`init.lisp` set the font (a path to a .ttf, .otf or .ttc file; `~/` is your home folder; on
Windows write `"C:/Users/me/..."` with `/`, or double the backslashes: `"C:\\Users\\me\\..."`); the
default is the bundled DejaVu Sans Mono (`assets/fonts/`). A font that can't be opened is named
in the log (`CTRL-x h l`). Bold and italic use the family's own
faces when they're beside it (`VictorMono-Italic.ttf` next to `VictorMono-Regular.ttf`, the faces
of a `.ttc`, a variable font's weights), and are drawn from the regular face otherwise. Characters the font hasn't got (emoji,
Chinese, Japanese, Korean, symbols) come from the system's fonts, as in a terminal, emoji in
colour. The icons of Nerd Font and Powerline prompts (private-use characters) don't: they need a
Nerd Font, either `GUI-FONT` itself or "Symbols Nerd Font Mono"
(`SymbolsNerdFontMono-Regular.ttf`) installed, beside `GUI-FONT`, or in `assets/fonts/`;
without one they show as the font's box. HiDPI screens get it all at their full resolution.

How it works: the window is one more screen driver (`src/core/terminal.h`), like a daemon
client's. Frames go through the same ANSI parser terminal panes use into a grid of cells, which
`src/gui/gui_sdl.c` draws; keys go the other way as the bytes a terminal would send. There is
no second editor to keep in step. Checking it for leaks:
`LSAN_OPTIONS=suppressions=tools/lsan-gui.supp` with an ASan build, or valgrind with
`--suppressions=tools/valgrind-gui.supp` (both only hide what SDL's X11 driver keeps in Xlib).

## Daemon mode: several windows on one editor

```
narval --daemon          # start the daemon in the background (--foreground: in this terminal)
narval -c [file]         # open a window on it, from any terminal (starts one if none runs)
narval --kill            # stop it (refused while a buffer is unsaved; --force to insist)
```

A daemon in the background writes what it has to say to `~/.narval/daemon-server.log`
(`daemon-NAME.log` for a named one). One in the foreground stops on Ctrl-C, but asks
first when a buffer is unsaved: a second Ctrl-C within a few seconds stops it anyway. Closing
its terminal, or SIGTERM, stops it at once. Either way the unsaved changes are kept in
`~/.narval/autosave` and offered back when the file is opened again. Answering `n`
there throws the changes away; ESC or anything but `y` keeps them, as a
`kept-…` file in that folder, and doesn't ask again.

Every window shares the daemon's buffers, Lisp config, language servers and terminal panes,
and has its own splits (each pane with its own cursor, even on a file another window shows),
popups, status line and working directory (where its `narval -c` ran:
the open-file prompt, dired and new terminal panes start there
when no project is open; with one, they start at the project root). Each project has its own debug
session, so two projects can be debugged at once; a session's stops and output go to the window
that last drove it. A prompt open in one window (open-file, M-x, a y/n question) doesn't stop
the others; they just can't kill or edit the buffer it was asked about until it closes. Ctrl-x
Ctrl-c in a window closes only that window. Several daemons can run side by side:
`--daemon=work`, then `narval -c --name=work`
and `narval --kill=work`. On Unix the windows reach the daemon through a socket in a private
directory (`$XDG_RUNTIME_DIR/narval/`, else `/tmp/narval-<uid>/`); on Windows through a named
pipe only the current user can open.

### narval as `$EDITOR`

```
export EDITOR="narval -w"      # git commit, crontab -e, sudoedit, psql's \e ...
narval -w [+LINE] file...      # for programs that wait on their editor
```

`-w` (`--wait`) ends when the editing does. With a daemon running (`--name=NAME` picks one), the
files open in a new window on it, so they start at once with your buffers and language servers warm,
and the command returns when that window is closed with Ctrl-x Ctrl-c. With none, narval runs right
there in the terminal, as it always has. `-c -w` starts the daemon when there is none.

* Quitting a window with a file that someone waits for unsaved asks first; a second quit leaves the
  changes out. What a `-w` window opened is closed with it, so the daemon doesn't keep stale copies
  of `COMMIT_EDITMSG` and the like.
* The exit status is 0 when you quit, and 1 after `M-x editor-abort` (quit, unsaved changes and all),
  which `git commit` and `crontab` read as "don't go on". A daemon stopped under the window counts as 1.
* `+LINE` before a file puts the cursor there (`psql`'s `\e` and others pass it); `--` ends the
  options, as `sudoedit` expects. A file really named `+12` is `./+12`.


## Debugging

Narval talks the Debug Adapter Protocol, so it debugs with whatever adapter a language has:
`gdb` 14 or later for C (`gdb -i dap`), `lldb-dap` on macOS, `debugpy` for Python. Each
language package names its adapter, like it names its language server:

```lisp
(dap-adapter "c" "gdb" "-q" "-i" "dap")   ; packages/c does this (xcrun lldb-dap on macOS)
```

An adapter that talks over TCP rather than stdio gets `{port}` where it is told which port to
listen on; narval picks a free one and connects to it. One that is already running is named by
its address instead of a command:

```lisp
(dap-adapter "go" "dlv" "dap" "--listen=127.0.0.1:{port}")
(dap-adapter "js" "tcp:127.0.0.1:8123")
```

An association list after the command gives launch arguments every session gets unless it sets
them itself; on macOS packages/c uses it for lldb's `sourceMap`, so breakpoints in files under
`/tmp` or `/var` (links into `/private`) are found.

Everything is under Ctrl-x B, and inside the `*debug*` panel the same keys work without the
prefix (c, n, i, u, q, p, e, g, o). There are no function keys by default (on a Mac the F-row
is media keys, and F11 is Show Desktop); bind them in personal-config if you like,
`(map-key "F5" debug-continue "no-prefix")`.

| keybind      | command                                                  |
|--------------|----------------------------------------------------------|
| Ctrl-x B b   | toggle a breakpoint on the cursor's line (Ctrl-x B k: with a condition) |
| Ctrl-x B h   | stop there only from a given hit on (`3`; gdb also takes `> 5`, `% 2`) |
| Ctrl-x B L   | a logpoint: log `i is {i}` there instead of stopping     |
| Ctrl-x B E   | which exceptions stop the program (the adapter's filters: debugpy's `raised`, gdb's `throw`) |
| Ctrl-x B c   | start (asks for the program and its arguments), or continue |
| Ctrl-x B a   | attach to a running program, picked from your processes (Ctrl-x B q detaches) |
| Ctrl-x B n / i | next line / step into                                  |
| Ctrl-x B u   | step out                                                 |
| Ctrl-x B p   | pause                                                    |
| Ctrl-x B q   | stop                                                     |
| Ctrl-x B e   | evaluate an expression in the selected frame             |
| Ctrl-x B w / W | watch an expression (its value is in the panel at every stop) / stop watching it |
| Ctrl-x B g   | a command for the debugger itself (gdb's `info registers`, lldb's `bt`) |
| Ctrl-x B o   | everything the program printed                           |
| Ctrl-x B l / x | list the breakpoints / remove them all                 |

While the program is paused, the `*debug*` panel shows the call stack, the watch expressions,
the variables (ENTER selects a frame or opens a struct) and the end of the output, and the lines
up to the current one show the values of the variables they use (`(define DEBUG-INLINE-VALUES
#f)` hides them); the gutter shows `▶` on the
current line, `●` on breakpoints, `◆` on those with a condition or a hit count and `◉` on
logpoints, which follow the code as you edit. Breakpoints are kept
in `~/.narval/breakpoints` from one run to the next, and a session only gets those in its own
project (the files under its root, or under the working directory). For anything the
Ctrl-x B c prompt doesn't cover, hand the adapter its own launch arguments, e.g. in a project's
`.narval/init.lisp`:

```lisp
(define (debug-tests)
  (debug-start '(("program" . "build/test_buffer") ("args" "-v")
                 ("stopAtBeginningOfMainSubprogram" . #t))))
```

A program that reads the keyboard or draws on the terminal (curses) can run in a terminal pane
of its own, `*debuggee*`, which takes the keys (ESC gives them back to the editor): ask the
adapter for it, with `("console" . "integratedTerminal")` for debugpy or `("runInTerminal" . #t)`
for lldb-dap. gdb has no such option; its program's output arrives in the panel.

Without that, the adapter runs the program with no terminal: its output comes to the panel, but
nothing is typed to it, so a program that reads stdin just waits (after a few seconds the editor
says so). On macOS, lldb-dap's terminal mode has lldb attach to lldb-dap itself, which macOS
refuses for a program Apple signed, and Xcode's lldb-dap is one: the session fails with "Timed
out trying to get messages from the runInTerminal launcher". `tools/lldb-dap-copy.sh` makes a
copy signed on your Mac (an ad-hoc signature, using Xcode's LLDB through links; run it again after
an Xcode update) and prints its path. (Homebrew's llvm `lldb-dap` isn't signed by Apple either and
should work too; it wasn't tried.) Register it under another extension and ask for it when starting:

```lisp
(dap-adapter "c2" "/Users/me/.narval/lldb-dap/Developer/usr/bin/lldb-dap" c--lldb-launch)
(define (debug-in-terminal)
  (debug-start '(("adapter" . "c2") ("program" . "build/app") ("console" . "integratedTerminal"))))
```

The hooks `debug-stopped` (path line reason) and `debug-exited` (exit-code) let a config react,
and `debug-frames`, `debug-breakpoints`, `debug-watches` and `debug-state` read the session from Lisp.

## Packages

Everything beyond the core editor is a package: a folder with an `init.lisp`, loaded by
`(add-package "name")`. The bundled ones (`packages/` here) are installed by `install.sh` /
`install.ps1` and versioned with the editor. For other packages, declare them in
`~/.narval/packages/personal-config/init.lisp`:

```lisp
(use-package "rainbow" "https://example.org/rainbow.git")           ; default branch
(use-package "rainbow" "https://example.org/rainbow.git" "v1.2.0")  ; a tag, branch or commit
(use-package "rainbow" "https://example.org/rainbow.git" "latest")  ; the highest version tag
(use-package "mine" "~/code/narval-mine")                           ; a folder, loaded in place
```

A declared package that's missing is cloned when narval starts, then loaded in the order the
lines are written. The commit each one is at goes to `personal-config/packages.lock`; with that
folder on another machine, `narval --sync-packages` installs exactly the same commits without
opening the editor. `CTRL-x c l` lists every package (version, commit, loaded or not) and
installs (`i`), updates after showing the new commits (`u`, `U` for all), rolls back (`r`) and
removes (`d`) them. Updates apply at the next start, or at `CTRL-x c r`.

A package can describe itself in a `package.lisp` next to its `init.lisp` (read, never run):

```lisp
(define-package "git-blame"
  (version "1.2.0")
  (description "Blame annotations in the gutter")
  (requires ("narval" "3.4") ("git" "3.3"))
  (sources ("git" "https://example.org/narval-git.git")))
```

`add-package` then loads what it requires first and refuses it on an older narval, and
installing it installs its missing requirements. `(define package-index-url "...")` points at a
git repository whose `index.lisp` lists packages by name, for `use-package` without a URL and
`M-x package-search`. All the details are at the top of
[`packages/package/init.lisp`](packages/package/init.lisp).

`NARVAL_HOME` moves `~/.narval` elsewhere (tests, a portable copy). `meson test` runs the
package manager end to end against throwaway repositories (`test/test_packages.sh`).

## Windows notes

Things that work differently on Windows:

- **Your files** live in `%USERPROFILE%\.narval`, the Windows equivalent of `~/.narval`.
- **Terminal panes** run PowerShell (`pwsh` if installed, else Windows PowerShell). Set
  `NARVAL_SHELL` to use another shell, e.g. `cmd.exe`.
- **dired's `!`** (and `shell-run` in Lisp) runs its command in PowerShell rather than `sh`.
- **Git integration** needs [Git for Windows](https://gitforwindows.org) (`winget install Git.Git`).
  Without it, project search and the file finder still work, on plain directories.
- **Language servers** installed with npm (`typescript-language-server`, `pyright-langserver`, ...)
  are found as usual: their `.cmd` launchers work.

## How narval talks to the operating system

Everything narval needs from the OS — the terminal, waiting for input, running programs,
terminal panes, files and directories, the clipboard, time — is declared in
[`src/os/os.h`](src/os/os.h) and implemented by one of two small libraries:

| Library               | Source                 | For                       |
|-----------------------|------------------------|---------------------------|
| `libnarval-os-posix`  | `src/os/os_posix.c`    | Linux, macOS, BSD         |
| `libnarval-os-win32`  | `src/os/os_win32.c`    | Windows 10 (1809+) and 11 |

The rest of the editor is plain C99 plus `os.h`: no `<unistd.h>`, no `<windows.h>`, no
`#ifdef _WIN32`. That's checked, not just intended — the editor is compiled without any
feature-test macros and with `-Werror=implicit-function-declaration`, so calling a POSIX or
Windows function outside `src/os/` doesn't build, and `meson test` runs
`tools/check_os_boundary.sh` to catch OS headers and platform `#ifdef`s.
It also runs the unit tests in `test/` (UTF-8 helpers, buffer edits with undo/redo, the
terminal output parser), which link the editor's code without `main.c`.

As a result, behaviour is the same everywhere:

- Programs are always started from an argument list, never a shell string: git, language
  servers, `process-run`. Only `shell-run` (dired's `!`) goes through a shell, on purpose.
- dired's delete, rename, copy and mkdir are the editor's own file operations, not `rm`, `mv`,
  `cp` and `mkdir`.
- Project search and the file finder use git inside a repository, and their own directory walk
  and search elsewhere — no `find` or `grep` needed.
- Files using CRLF line endings are edited without stray `^M`s and saved back as CRLF; new
  files are saved with LF.

Porting narval to another system means writing one more `os_*.c` against `os.h` (and a line in
`meson.build` to pick it).

## Development

**Publishing a release** (maintainers): push a tag starting with `v`
(`git tag v4.1.0 && git push origin v4.1.0`). CI attaches the Windows zip, a source tarball and
the `.deb` and `.rpm` packages, for x86_64 and ARM (the architecture the runner isn't is
cross-compiled), and the macOS `.dmg` and tarball to the release. It runs on a
[Mac runner](packaging/README.md#the-mac-runner) (`.gitea/workflows/release-windows.yml`; the
scripts are in [packaging/](packaging/README.md)). A GitHub mirror builds the same files with the same
scripts and attaches them to a GitHub release (`.github/workflows/release.yml`).

To cross-compile `narval.exe` from Linux: `meson setup --cross-file cross/mingw-w64.ini build-windows && meson compile -C build-windows`
(needs the `mingw-w64` package).
Adding `--cross-file cross/wine.ini` to that setup lets `meson test -C build-windows` run the
Windows test programs under Wine.

**Checking memory** (developers): build with AddressSanitizer and UndefinedBehaviorSanitizer:
`meson setup -Db_sanitize=address,undefined -Dbuildtype=debug build-asan && meson compile -C build-asan`.
Everything outside `src/os/` is the same code on every platform, so Linux or macOS catches
most problems. For the Windows layer, do the same from an MSYS2 **CLANG64** shell (gcc has no
AddressSanitizer on Windows), and run `build-asan\narval.exe` with `C:\msys64\clang64\bin` on
`PATH` (the sanitizer runtime is a DLL). Dr. Memory doesn't start on Windows 11 24H2.
Leaks: every `galloc` is tracked. `CTRL-x m` (memory inspector) lists the live blocks grouped
by the file and line that allocated them (`v` for one row per block, `s` to sort, `ENTER` opens
that line). To find a leak, press `b` to mark a baseline, do the thing that leaks (open and close
a file, say), then `r`: only the sites that changed since are listed, with by how much (`B` drops the
baseline). A debug build (`install.sh --debug`, `install.ps1 -DebugBuild`) also writes what is
still allocated at exit to `~/.narval/memory-at-exit.log`, grouped by allocation site. In narval-gui, SDL and SDL_ttf
allocate through galloc too and show up as `SDL:0`. Both views also give galloc's own
bookkeeping and the whole process heap, so what galloc can't see (libc's buffers, FreeType)
is the difference between the two. The inspector's last figure is the one the system's monitor
shows (Activity Monitor's Memory on macOS, top's RES on Linux, Task Manager's Commit size on
Windows): the heap plus the program and its libraries, stacks, what malloc keeps after a free
and, in narval-gui, the window's textures. That one is always the largest.


## License

MIT, see [LICENSE](LICENSE). `src/lisp/lisp.h` and `src/base/cJSON.c` are vendored, also under MIT.
