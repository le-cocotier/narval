project('narval', 'c',
  version : '4.3.2',
  default_options : [
    'c_std=c99'
  ]
)

cc = meson.get_compiler('c')
m = cc.find_library('m', required: false)
is_windows = host_machine.system() == 'windows'

add_project_arguments('-g', language : 'c')

# Headers are included from the source root: #include "base/utf8.h", wherever
# the including file is (src/<folder>/, test/, main.c).
add_project_arguments('-I' + meson.current_source_dir() / 'src', language : 'c')

# House rule: every variable is declared at the top of its function. The
# compiler can only enforce part of it (a declaration after a statement in
# the same block) — declarations opening a nested block or a for-loop
# header aren't flagged, so keep to the rule by hand there too.
add_project_arguments('-Wdeclaration-after-statement', language : 'c')

# Fuzzing builds instrument all the code for libFuzzer's coverage feedback.
if get_option('fuzzers')
  add_project_arguments('-fsanitize=fuzzer-no-link', language : 'c')
endif

# ─── The OS layer ─────────────────────────────────────────────────────────────
# Everything narval needs from the operating system is declared in
# src/os/os.h and implemented by exactly one of two libraries:
#   libnarval-os-posix  src/os/os_posix.c  Linux, macOS, BSD
#   libnarval-os-win32  src/os/os_win32.c  Windows 10 1809+ / 11
# They're the only code allowed OS headers or POSIX/Win32 calls
# (tools/check_os_boundary.sh checks it).
if is_windows
  # MinGW-w64 gcc or clang (llvm-mingw, MSYS2 CLANG64); not MSVC or clang-cl.
  if cc.get_argument_syntax() == 'msvc'
    error('Windows builds need MinGW-w64 gcc or clang (MSYS2 UCRT64/CLANG64, WinLibs, llvm-mingw, or a cross-compiler); MSVC is not supported.')
  endif
  os_lib = static_library('narval-os-win32',
    'src/os/os_win32.c',
    c_args : ['-D_WIN32_WINNT=0x0A00'],
    dependencies : [cc.find_library('user32'),    # clipboard
                    cc.find_library('shell32'),   # file operations
                    cc.find_library('advapi32'),  # the daemon pipe's permissions
                    cc.find_library('ws2_32')])   # debug adapters over TCP
else
  os_lib = static_library('narval-os-posix',
    'src/os/os_posix.c',
    # forkpty, realpath, ...: this library is the POSIX one.
    c_args : ['-D_GNU_SOURCE'],
    # forkpty() lives in libutil on Linux; on macOS/BSD it is in libc and
    # this lookup simply finds nothing, which is why it is not `required`.
    # pthreads: galloc's lock (os_alloc_lock).
    dependencies : [cc.find_library('util', required : false),
                    dependency('threads')])
endif

# ─── The editor ───────────────────────────────────────────────────────────────
# Plain C99: no _GNU_SOURCE or other feature-test macros, so the C library
# declares only standard C (glibc hides strdup, popen, fork, ... under
# -std=c99), and calling anything else is an error rather than a warning.
# What the editor needs beyond standard C comes from os.h, or from its own
# utils.c.
core_args = [
  '-Werror=implicit-function-declaration',
  # lisp.h maps files with mmap() unless told not to; stdio is portable.
  '-DLISP_NO_MMAP',
  # Where __FILE__ paths (relative to the build directory) start from, so
  # the memory inspector can open the line that allocated a block.
  '-DNARVAL_BUILD_DIR="' + meson.current_build_dir().replace('\\', '/') + '"',
]
link_args = []
extra_sources = []
if is_windows
  # C99 printf (%zu, %lld, ...) instead of msvcrt.dll's, which lacks them.
  core_args += ['-D__USE_MINGW_ANSI_STDIO=1']
  # The manifest sets the process code page to UTF-8, so the C runtime's
  # fopen() takes UTF-8 paths, as on Unix (see windows/narval.manifest).
  extra_sources += import('windows').compile_resources('windows/narval.rc',
    depend_files : files('windows/narval.manifest'))
  # One self-contained narval.exe: no libgcc DLLs to ship next to it.
  # Not for a sanitizer build (clang's AddressSanitizer on Windows only
  # comes as a DLL, libclang_rt.asan_dynamic-x86_64.dll).
  if get_option('b_sanitize') == 'none'
    link_args += ['-static']
  endif
endif

src_files = files(
  'src/core/editor_op.c',
  'src/buffer/syntax_highlighter.c',
  'src/core/file_io.c',
  'src/core/autosave.c',
  'src/core/init.c',
  'src/core/config_load.c',
  'src/diagnostics/debug_view.c',
  'src/core/input.c',
  'src/core/output.c',
  'src/ui/status_bar.c',
  'src/core/terminal.c',
  'src/builtins/builtins_core.c',
  'src/builtins/builtins_move.c',
  'src/builtins/builtins_edit.c',
  'src/builtins/builtins_buffers.c',
  'src/builtins/builtins_lsp.c',
  'src/builtins/builtins_system.c',
  'src/builtins/builtins_syntax.c',
  'src/builtins/builtins_debug.c',
  'src/buffer/buffer.c',
  'src/buffer/buffer_undo.c',
  'src/buffer/fold.c',
  'src/buffer/snippet.c',
  'src/buffer/buffer_edit.c',
  'src/buffer/buffer_find.c',
  'src/buffer/buffer_git.c',
  'src/lsp/buffer_lsp.c',
  'src/ui/split_screen.c',
  'src/ui/splash.c',
  'src/core/key_reader.c',
  'src/lsp/lsp_client.c',
  'src/lsp/lsp_sync.c',
  'src/lsp/lsp_compile.c',
  'src/lsp/lsp_requests.c',
  'src/lsp/lsp_symbols.c',
  'src/lsp/lsp_highlight.c',
  'src/dap/breakpoints.c',
  'src/dap/dap.c',
  'src/dap/debug_ui.c',
  'src/lsp/lsp_ui.c',
  'src/lsp/word_completion.c',
  'src/project/word_index.c',
  'src/ui/buffer_switcher.c',
  'src/ui/list_popup.c',
  'src/diagnostics/memory_inspector.c',
  'src/process/pty_session.c',
  'src/ui/which_key.c',
  'src/ui/popup_ui.c',
  'src/process/async_process.c',
  'src/lsp/lsp_install.c',
  'src/project/project.c',
  'src/project/project_search.c',
  'src/project/session.c',
  'src/project/jumplist.c',
  'src/project/compile_parse.c',
  'src/project/compile.c',
  'src/ui/file_finder.c',
  'src/project/packages.c',
  'src/buffer/replace.c',
  'src/core/macro.c',
  'src/core/describe.c',
  'src/core/settings.c',
  'src/core/lisp_gc.c',
  'src/daemon/daemon.c',
  'src/daemon/daemon_client.c',
  'src/daemon/daemon_frame.c'
)

# The libraries below the editor (docs/SPLIT-PLAN.md; tools/check_layers.sh
# checks that none of them includes anything above it or uses the editor's
# state E). Each knows only itself and the layers under it:
#   narval-os    the operating system (above)
#   narval-base  allocation, strings, UTF-8, JSON, the JSON-RPC stream,
#                subprocesses, the debug log: nothing of the editor
#   narval-lisp  the Lisp interpreter
#   narval-term  the terminal: the screen driver, the ANSI parser and the
#                screen diff, on rows of text, with no Buffer
base_lib = static_library('narval-base',
  files(
    'src/base/gutils.c',
    'src/base/utils.c',
    'src/base/append_buffer.c',
    'src/base/cJSON.c',
    'src/base/json_arena.c',
    'src/base/jsonrpc_stream.c',
    'src/base/subprocess.c',
    'src/base/project_files.c',
    'src/base/utf8.c',
    'src/base/debug_log.c',
    'src/base/text_rows.c'
  ),
  c_args : core_args,
  link_with : os_lib,
  dependencies : [m]
)

term_lib = static_library('narval-term',
  files(
    'src/term/ansi_parser.c',
    'src/term/term_render.c',
    'src/term/screen_diff.c',
    'src/term/screen_driver.c'
  ),
  c_args : core_args,
  link_with : [base_lib, os_lib]
)

# The Lisp interpreter. lisp.h and lisp_lib.h are single-header libraries;
# src/lisp/lisp_impl.c compiles their implementation, alone, so it can do without
# the declaration-after-statement warning that is house rule everywhere else
# (the vendored code mixes the two).
lisp_lib = static_library('narval-lisp',
  'src/lisp/lisp_impl.c',
  c_args : core_args + ['-Wno-declaration-after-statement'],
  link_with : [base_lib, os_lib]
)

# Each library linked by itself with the ones below it (test/layer_link.c):
# a function or global it takes from a layer above is an undefined reference.
layer_main = files('test/layer_link.c')
test('link-base', executable('layer_base', layer_main,
  link_whole : base_lib, dependencies : [m]))
test('link-lisp', executable('layer_lisp', layer_main,
  link_whole : [lisp_lib, base_lib], dependencies : [m]))
test('link-term', executable('layer_term', layer_main,
  link_whole : [term_lib, base_lib], dependencies : [m]))

# Everything but main(), so the unit tests link the same code.
core_lib = static_library('narval-core',
  src_files,
  c_args : core_args,
  link_with : [term_lib, base_lib, lisp_lib, os_lib],
  dependencies : [m]
)

narval_exe = executable('narval',
  files('main.c') + extra_sources,
  c_args : core_args,
  link_with : [core_lib, os_lib],
  dependencies : [m],
  link_args : link_args,
  install : true
)

# `meson install` (what Homebrew, the .deb/.rpm and the AUR package run):
# bin/narval, plus the default config, the bundled packages and the splash
# screen in share/narval. narval finds them from its own path at start
# (utilDataDir()), sets up ~/.narval from them the first time, and loads
# bundled packages from there, so they upgrade with the editor.
# install.sh and install.ps1 don't use this: they copy into ~/.narval.
if not is_windows
  narval_data = get_option('datadir') / 'narval'
  install_subdir('config', install_dir : narval_data)
  install_subdir('packages', install_dir : narval_data,
    exclude_files : ['lisp_log.err'])
  install_subdir('assets', install_dir : narval_data)
endif

# The OS boundary, checked: no file outside src/os/ includes an OS header.
test('os-boundary', find_program('tools/check_os_boundary.sh'),
  args : [meson.current_source_dir()])

# Every allocation goes through galloc, so the memory inspector sees it.
test('galloc', find_program('tools/check_galloc.sh'),
  args : [meson.current_source_dir()])

# The layering of the libraries: base, lisp and term include nothing above
# them and use no `E`. (That each links by itself is checked above.)
test('layers', find_program('tools/check_layers.sh'),
  args : [meson.current_source_dir(), '--strict'])

# ─── narval-gui ───────────────────────────────────────────────────────────────
# The same editor in a window of its own (src/gui/gui_sdl.c): main.c built
# with NARVAL_GUI, the window as one more ScreenDriver. Needs SDL3 and
# SDL3_ttf (brew install sdl3 sdl3_ttf; MSYS2 mingw-w64-*-sdl3 and
# -sdl3-ttf; a distro's libsdl3-dev and libsdl3-ttf-dev). Built when they
# are found; -Dgui=enabled makes them required, -Dgui=disabled skips it.
sdl3_dep = dependency('sdl3', required : get_option('gui'))
sdl3_ttf_dep = dependency('sdl3-ttf', required : get_option('gui'))
gui_found = sdl3_dep.found() and sdl3_ttf_dep.found()
if gui_found
  gui_deps = [m, sdl3_dep, sdl3_ttf_dep]
  gui_sources = []
  if is_windows
    # narval.exe's manifest, plus the app's icon.
    gui_sources += import('windows').compile_resources('windows/narval-gui.rc',
      include_directories : include_directories('windows', 'assets/icons'),
      depend_files : files('windows/narval.manifest', 'assets/icons/narval.ico'))
  endif
  # The title bar in the theme's colour (src/os/os_window.c): the
  # Objective-C runtime on macOS, DWM on Windows.
  gui_os_deps = []
  if is_windows
    gui_os_deps += cc.find_library('dwmapi')
  elif host_machine.system() == 'darwin'
    # A link flag, not find_library(): the runtime only comes as a dylib, and
    # -Dprefer_static (packaging/macos/build-packages.sh) would ask for a .a.
    gui_os_deps += declare_dependency(link_args : '-lobjc')
  endif
  gui_os_lib = static_library('narval-os-window',
    'src/os/os_window.c',
    c_args : is_windows ? ['-D_WIN32_WINNT=0x0A00'] : [],
    dependencies : gui_os_deps)
  gui_deps += gui_os_deps
  gui_lib = static_library('narval-gui',
    'src/gui/gui_sdl.c', 'src/gui/gui_draw.c', 'src/gui/gui_font.c',
    c_args : core_args,
    link_with : gui_os_lib,
    dependencies : gui_deps)
  executable('narval-gui',
    files('main.c') + gui_sources,
    c_args : core_args + ['-DNARVAL_GUI'],
    link_with : [gui_lib, core_lib, os_lib],
    dependencies : gui_deps,
    # SDL3 comes as a DLL on Windows (SDL3.dll, SDL3_ttf.dll beside it).
    link_args : is_windows ? [] : link_args,
    win_subsystem : 'windows',
    install : true)
  # The window with SDL's dummy video driver: keys in, cells drawn. Not
  # the offscreen one: on macOS SDL gives its windows OpenGL by default,
  # which offscreen only has through EGL, and macOS has no EGL ("Could
  # not initialize OpenGL / GLES library").
  test('gui', executable('test_gui',
    files('test/test_gui.c', 'test/test.c') + extra_sources,
    c_args : core_args,
    link_with : [gui_lib, core_lib, os_lib],
    dependencies : gui_deps,
    link_args : is_windows ? [] : link_args),
    args : [meson.current_source_dir() / 'assets/fonts/DejaVuSansMono.ttf'],
    env : ['SDL_VIDEO_DRIVER=dummy',
           'NARVAL_DATA_DIR=' + meson.current_source_dir() / 'test/fixtures/data'])
  # Linux and the BSDs: in the desktop's app launcher and search, with its
  # icon. macOS gets Narval.app instead (packaging/macos/make-app.sh, run
  # by install.sh), Windows a Start menu shortcut (install.ps1).
  if not is_windows and host_machine.system() != 'darwin'
    install_data('packaging/desktop/dev.narval.editor.desktop',
      install_dir : get_option('datadir') / 'applications')
    install_data('assets/icons/narval.svg',
      install_dir : get_option('datadir') / 'icons/hicolor/scalable/apps')
    install_data('assets/icons/narval.png',
      install_dir : get_option('datadir') / 'icons/hicolor/256x256/apps')
  endif
endif

# Unit tests (test/): each is a small program linked against the editor's
# code; test/test.c stands in for main.c's globals. On Windows they get
# narval.exe's manifest too, so file names are UTF-8 for them as well.
foreach t : ['utf8', 'keys', 'buffer', 'ansi_parser', 'os', 'completion', 'packages', 'highlight', 'lsp_symbols', 'breakpoints', 'lisp_lib',
           'utils', 'jsonrpc_stream', 'daemon_frame', 'macro', 'settings', 'lsp_install', 'lsp_completion', 'lsp_start',
           'dap', 'debug_log', 'project_grep', 'lsp_highlight', 'session', 'snippet', 'jumplist', 'compile', 'lsp_compile', 'word_completion', 'fold']
  test(t, executable('test_' + t,
    files('test/test_' + t + '.c', 'test/test.c') + extra_sources,
    c_args : core_args,
    link_with : [core_lib, os_lib],
    dependencies : [m],
    link_args : link_args))
endforeach

# Reloading the config: initEditor() on a config of its own, kept in the
# build directory (HOME too, for ~/.narval/projects and the Lisp log).
reload_home = meson.current_build_dir() / 'config-reload-home'
test('config_reload', executable('test_config_reload',
    files('test/test_config_reload.c', 'test/test.c') + extra_sources,
    c_args : core_args,
    link_with : [core_lib, os_lib],
    dependencies : [m],
    link_args : link_args),
  env : ['NARVAL_HOME=' + reload_home, 'NARVAL_DATA_DIR=' + reload_home,
         'HOME=' + reload_home, 'USERPROFILE=' + reload_home])

# Headless tests (POSIX), narval in a pseudo-terminal. The smoke test opens
# a file, types, saves and quits; under a sanitizer build it fails on any
# report, leaks included.
python3 = find_program('python3', required : false)
if python3.found() and not is_windows
  test('smoke', python3,
    args : [files('tools/smoke_test.py'), narval_exe, meson.current_source_dir()],
    timeout : 60)
  # What's on screen, through pyte (tools/pty_harness.py): TAB completion,
  # full-screen programs (less, vim) in a terminal pane, the debugger, the
  # daemon. One meson test per pty test, so each has its own timeout and a
  # failure names the test; `meson test --suite pty` runs them all. Skipped
  # without pyte (python3-pyte).
  pty_tests = run_command(python3, files('tools/pty_tests.py'), '--list',
    check : true).stdout().split()
  foreach t : pty_tests
    test('pty-' + t, python3,
      args : [files('tools/pty_tests.py'), narval_exe, meson.current_source_dir(), t],
      suite : 'pty',
      timeout : 240)
  endforeach
endif

# Fuzz targets (test/fuzz/). By default each is built with a small main()
# that runs it over its seed corpus, as a regression test. With clang and
# -Dfuzzers=true they're libFuzzer programs instead; see test/fuzz/README.md.
foreach f : ['ansi_parser', 'lsp']
  if get_option('fuzzers')
    executable('fuzz_' + f,
      files('test/fuzz/fuzz_' + f + '.c', 'test/test.c'),
      c_args : core_args,
      link_with : [core_lib, os_lib],
      dependencies : [m],
      link_args : ['-fsanitize=fuzzer'])
  else
    test('fuzz-corpus-' + f, executable('fuzz_' + f,
      files('test/fuzz/fuzz_' + f + '.c', 'test/fuzz/run_corpus.c', 'test/test.c'),
      c_args : core_args,
      link_with : [core_lib, os_lib],
      dependencies : [m],
      link_args : link_args),
      args : [meson.current_source_dir() / 'test/fuzz/corpus' / f])
  endif
endforeach

# The package manager end to end (test/test_packages.sh): narval
# --sync-packages against throwaway package repositories. A shell script
# with file:// git remotes, so not on Windows.
if not is_windows
  test('package-manager', find_program('test/test_packages.sh'),
    args : [narval_exe.full_path(), meson.current_source_dir()],
    depends : narval_exe,
    timeout : 300)
  # An installed narval sets up ~/.narval and loads the bundled packages
  # from its install (test/test_installed.sh).
  test('installed', find_program('test/test_installed.sh'),
    args : [narval_exe.full_path(), meson.current_source_dir()],
    depends : narval_exe)
  # A fresh install colours files without asking about a server or binding
  # a key (test/test_default_syntax.sh).
  test('default-syntax', find_program('test/test_default_syntax.sh'),
    args : [narval_exe.full_path(), meson.current_source_dir()],
    depends : narval_exe)
endif
