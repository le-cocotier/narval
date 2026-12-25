/**
 * \file main.c
 * \author Arthur Barraux
 * \brief Base file of Narval text editor. Contain functions for terminal
 * interactions. \version 0.1 \date 21 septembre 2024
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "buffer/buffer.h"
#include "builtins/builtins.h"
#include "core/config_load.h"
#include "daemon/daemon.h"
#include "core/data.h"
#include "base/define.h"
#include "core/editor_op.h"
#include "base/galloc.h"
#include "core/init.h"
#include "os/os.h"
#include "core/settings.h"
#include "project/session.h"
#include "ui/split_screen.h"
#include "core/terminal.h"
#include "base/utf8.h"
#include "base/utils.h"

// narval-gui is this file built with NARVAL_GUI: the same editor, in a
// window (src/gui/gui.h). SDL_main.h gives Windows its WinMain.
#ifdef NARVAL_GUI
#include "gui/gui.h"
#include <SDL3/SDL_main.h>
#endif

EditorConfig E;
int buffer_id = 0;

#ifdef APP_DEBUG
// Debug builds: whatever galloc still tracks once everything has been torn
// down is a leak (or something deliberately kept to the end). Written to
// ~/.narval/memory-at-exit.log, with a one-line summary on the terminal.
static void reportMemoryAtExit(void) {
  char path[OS_PATH_MAX];
  FILE *out;
  int left;
  long long heap_blocks;
  long long heap_bytes;
  snprintf(path, sizeof(path), "%s/memory-at-exit.log", utilNarvalDir());
  appDebugClose();
  out = fopen(path, "w");
  if (!out)
    return;
  left = gReportMemory(out);
  // galloc only sees its own blocks. The allocator's view covers the rest:
  // libc's (locale, stdio, this report's FILE), libraries', raw mallocs.
  if (os_heap_in_use(&heap_blocks, &heap_bytes) == 0) {
    if (heap_blocks >= 0)
      fprintf(out, "\nprocess heap: %lld blocks, %lld bytes in use", heap_blocks,
              heap_bytes);
    else
      fprintf(out, "\nprocess heap: %lld bytes in use", heap_bytes);
    fprintf(out, " (galloc's above included; the rest isn't narval's own)\n");
  }
  fclose(out);
  if (left > 0)
    printf("narval (debug): %d blocks still allocated at exit, see %s\n", left,
           path);
}
#endif

/**
 * @brief "--opt" gives "", "--opt=value" gives "value", anything else NULL.
 */
static const char *optionValue(const char *arg, const char *option) {
  const size_t n = strlen(option);
  if (strncmp(arg, option, n) != 0)
    return NULL;
  if (arg[n] == '\0')
    return "";
  return arg[n] == '=' ? arg + n + 1 : NULL;
}

/**
 * @brief What `narval --help` prints.
 */
static void printUsage(FILE *out) {
  fprintf(out,
          "Usage: narval [OPTION]... [[+LINE] FILE | FOLDER]...\n"
          "\n"
          "Edit FILEs, or list the files of a FOLDER. +LINE puts the cursor on\n"
          "that line of the file after it. With no argument, narval starts with\n"
          "its start screen (or the session it was last left in).\n"
          "\n"
          "Options:\n"
          "  -h, --help          show this help and exit\n"
          "  -v, --version       show the version and exit\n"
          "  -w, --wait          wait until the files are closed (for $EDITOR)\n"
          "  --                  what follows is file names, even if they start with -\n"
          "  --no-config         start without init.lisp, to mend a config in the way\n"
          "  --sync-packages     install the packages the config declares, then exit\n"
          "\n"
          "Daemon (one editor, many windows):\n"
          "  --daemon[=NAME]     start the daemon in the background\n"
          "  --foreground        with --daemon: keep it in this terminal\n"
          "  -c, --client[=NAME] open a window on the daemon\n"
          "  --kill[=NAME]       stop the daemon (--force: even with unsaved changes)\n"
          "  --force             see --kill\n"
          "  --name=NAME         which daemon, for any of the above\n"
          "\n"
          "Examples:\n"
          "  narval notes.txt            edit a file\n"
          "  narval src/ +42 main.c      list a folder, and open main.c at line 42\n"
          "  narval -- -odd-name.txt     a file whose name starts with -\n");
}

/**
 * @brief Looks at the command line before the editor starts anything.
 * @details Answers --help and --version, and turns an option narval doesn't
 * have into an error, rather than opening a file of that name. Options
 * stop at "--"; a lone "-" and "+LINE" are file arguments.
 * @return -1 to go on, else the exit status of the program
 */
static int checkArguments(const int argc, char *argv[]) {
  const char *arg;
  const char *value;
  int i;
  int end = argc; // first argument after "--", or argc

  for (i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--")) {
      end = i;
      break;
    }
  }
  for (i = 1; i < end; i++) {
    if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
      printUsage(stdout);
      return 0;
    }
  }
  for (i = 1; i < end; i++) {
    if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) {
      printf("Narval %s\n", NARVAL_VERSION);
      return 0;
    }
  }
  for (i = 1; i < end; i++) {
    arg = argv[i];
    if (arg[0] != '-' || arg[1] == '\0')
      continue; // a file, "+LINE", or "-" (a file name)
    if (!strcmp(arg, "-w") || !strcmp(arg, "--wait") || !strcmp(arg, "-c") ||
        !strcmp(arg, "--no-config") || !strcmp(arg, "--force") ||
        !strcmp(arg, "--foreground") || optionValue(arg, "--daemon") ||
        optionValue(arg, "--client") || optionValue(arg, "--kill"))
      continue;
    if (i == 1 && !strcmp(arg, "--sync-packages"))
      continue;
    if ((value = optionValue(arg, "--name")) != NULL) {
      if (value[0])
        continue;
      fprintf(stderr, "narval: option '--name' needs a name: --name=NAME\n");
      return 1;
    }
#ifdef NARVAL_GUI
    if (!strncmp(arg, "-psn_", 5))
      continue;
#endif
    fprintf(stderr,
            "narval: unknown option '%s'\nTry 'narval --help' for the options "
            "(and 'narval -- %s' to open a file of that name).\n",
            arg, arg);
    return 1;
  }
  return -1;
}

/**
 * @brief Tears the editor down once no Lisp evaluation is on the stack.
 */
static void editorTeardown(void) {
  // Only reached once the run loop has actually returned — no Lisp
  // evaluation is on the stack at this point, so it's safe to tear down
  // the interpreter here (editorQuit() used to do this while still
  // inside a live lisp_apply call, which was a use-after-free).
  deInitEditor();
  bFree_structs();
#ifdef APP_DEBUG
  reportMemoryAtExit();
#endif
}

/**
 * @brief narval --sync-packages: install what the config declares, without
 * opening the editor.
 * @details Loads the config as a normal start would, but with no screen
 * (E.batch): status messages are printed instead of drawn, and the package
 * manager installs missing packages in the foreground while init.lisp
 * loads. Then (package-sync) brings every declared package to its locked
 * commit and reports what it did. For a new machine, a container, or a
 * dotfiles bootstrap script.
 * @return the exit status: 0 when every package is installed and loads
 */
static int syncPackages(void) {
  int present = 0;
  int ok;
  Lisp sync;
  LispError error = LISP_ERROR_NONE;

  os_init();
  E.batch = 1;
  initEditor();
  sync = lisp_env_lookup(lisp_env(E.ctx), lisp_make_symbol("package-sync", E.ctx), &present);
  if (!present) {
    printf("narval: the \"package\" package isn't loaded by %s, so there is nothing to sync\n",
           E.init_file_path);
    ok = 0;
  } else {
    ok = lisp_is_true(lisp_eval(lisp_cons(sync, lisp_null(), E.ctx), &error, E.ctx)) &&
         error == LISP_ERROR_NONE;
    if (error != LISP_ERROR_NONE)
      printf("narval: package-sync failed: %s\n", lisp_error_string(error));
  }
  editorTeardown();
  return ok ? 0 : 1;
}

// Under `sudo narval`, ~/.narval is the user's (os_home_dir()): what root
// wrote there this time — logs, autosaves, packages a git clone fetched —
// goes back to them, so their own narval can still write it afterwards.
static void handBackNarvalDir(void) { os_hand_back(utilNarvalDir()); }

int main(const int argc, char *argv[]) {
  Utf8Char *splash_screen;
  EditorPane *active;
  Utf8Char *config_msg;
  char **files;
  const char *value;
  const char *name = DAEMON_DEFAULT_NAME;
  int n_files = 0;
  int daemon = 0;
  int client = 0;
  int kill = 0;
  int force = 0;
  int foreground = 0;
  int restored = 0;
  int wait = 0;
  int only_files = 0;
  int i;
  int rc;
  // The debug log's clock starts here: its lines are timed from now.
  logStartMs();
  rc = checkArguments(argc, argv);
  if (rc >= 0)
    return rc;
  // Before anything uses ~/.narval: the first start after the rename from
  // beluga moves ~/.beluga there.
  utilNarvalDir();
  // Also mends what an earlier sudo run left root's (one that crashed).
  if (os_sudo_user()) {
    handBackNarvalDir();
    atexit(handBackNarvalDir);
  }
  if (argc >= 2 && !strcmp(argv[1], "--sync-packages"))
    return syncPackages();

  //   narval [file]                       standalone, as always
  //   narval --daemon[=NAME]              the daemon (daemon.c), in the
  //                                       background; --foreground keeps
  //                                       it in this terminal
  //   narval -c | --client[=NAME] [file...]   a window on it
  //   narval --kill[=NAME] [--force]      stops it
  //   narval --no-config [file]           starts without init.lisp, to mend
  //                                       a config that is in the way
  //   --name=NAME                         which daemon, for any of these
  //   narval -w [+LINE] file...           for $EDITOR: waits for the
  //                                       editing to end (see below)
  //   --                                  what follows is files
  //   -h | --help, -v | --version         answered by checkArguments(), which
  //                                       also refuses an unknown option
  files = argc > 1 ? (char **)argv + 1 : NULL;
  for (i = 1; i < argc; i++) {
    if (only_files) {
      files[n_files++] = argv[i];
    } else if (!strcmp(argv[i], "--")) {
      only_files = 1; // sudoedit puts it before the file names
    } else if (!strcmp(argv[i], "-w") || !strcmp(argv[i], "--wait")) {
      wait = 1;
    } else if ((value = optionValue(argv[i], "--daemon")) != NULL) {
      daemon = 1;
      if (value[0])
        name = value;
    } else if (!strcmp(argv[i], "-c") ||
               (value = optionValue(argv[i], "--client")) != NULL) {
      client = 1;
      if (argv[i][1] == '-' && value[0])
        name = value;
    } else if ((value = optionValue(argv[i], "--kill")) != NULL) {
      kill = 1;
      if (value[0])
        name = value;
    } else if (!strcmp(argv[i], "--no-config")) {
      E.no_config = 1;
    } else if (!strcmp(argv[i], "--force")) {
      force = 1;
    } else if (!strcmp(argv[i], "--foreground")) {
      foreground = 1;
    } else if ((value = optionValue(argv[i], "--name")) != NULL && value[0]) {
      name = value;
#ifdef NARVAL_GUI
    } else if (!strncmp(argv[i], "-psn_", 5)) {
      // macOS's process serial number, given to an app the Finder starts
      // (older systems): not a file.
#endif
    } else {
      files[n_files++] = argv[i];
    }
  }

  // SIGPIPE ignored on Unix (a write to a dead shell or language server
  // must not kill the editor); binary stdio and a UTF-8 console on Windows.
  os_init();

  if (kill)
    return clientKill(name, force);
#ifndef NARVAL_GUI
  // $EDITOR: with a daemon running, the file opens in a window on it (quick,
  // and its buffers and language servers are warm), and this process ends
  // when that window is closed. With none, narval runs here in the
  // terminal as usual and ends when it is quit: `git commit` waits either
  // way. -c -w starts the daemon when there is none.
  if (wait && !client && !daemon && !E.no_config && clientDaemonRunning(name))
    client = 1;
#endif
  if (E.no_config && (client || daemon)) {
    fprintf(stderr, "narval: --no-config starts an editor of its own: use it without %s\n",
            client ? "-c" : "--daemon");
    return 1;
  }
  if (client)
    return clientMain(name, files, n_files, wait);
  if (daemon && !foreground) {
    rc = clientStartDaemon(name);
    if (rc == 0 && strcmp(name, DAEMON_DEFAULT_NAME) == 0)
      printf("narval daemon started. Open a window with: narval -c [file]\n");
    else if (rc == 0)
      printf("narval daemon \"%s\" started. Open a window with: narval -c --name=%s [file]\n",
             name, name);
    return rc;
  }
  if (daemon) {
    logInfo("narval %s starting as daemon \"%s\"", NARVAL_VERSION, name);
    rc = daemonMain(name);
    if (rc == 0)
      editorTeardown();
    return rc;
  }

  logInfo("narval %s starting%s%s", NARVAL_VERSION, n_files ? " on " : "",
          n_files ? files[0] : "");
  splash_screen = gcalloc(PATH_MAX, sizeof(Utf8Char));
  active = NULL;
  utf8Printf(splash_screen, PATH_MAX, "%s/assets/narval.txt", utilNarvalDir());

#ifdef NARVAL_GUI
  if (guiOpen(NULL) != 0)
    return 1;
#else
  enableRawMode();
#endif
  initEditor();
#ifdef NARVAL_GUI
  guiConfigure();
  editorSetConfigReloadListener(guiConfigure); // (config-reload)
#endif
  // A message init.lisp left (a package that couldn't load, a failed
  // use-package, ...) is worth more than the help line below: keep it.
  config_msg = NULL;
  if (*E.status_msg[0].character) {
    config_msg = gcalloc(PATH_MAX, sizeof(Utf8Char));
    utf8Cpy(config_msg, E.status_msg);
  }

  active = splitScreenGetActivePane();
  active->buffer_id = bufferCreate(splash_screen, READ_ONLY, FILE_BUFF);

  if (n_files >= 1) {
    bufferOpenArgs(NULL, files, n_files, NULL, 0, NULL);
  } else {
    // Before "after-init", so the dashboard only shows without a session.
    restored = sessionStart();
  }

  gfree(splash_screen); // Now guaranteed safe
  if (config_msg) {
    editorSetStatusMessage("%u", config_msg);
    gfree(config_msg);
  } else if (!restored) { // sessionStart() said what it reopened
    editorSetStatusMessage("HELP: Ctrl-x Ctrl-s = save | Ctrl-x Ctrl-c = quit");
  }
  // Everything in init.lisp (and every package) has loaded and the
  // startup buffers are open: a hook can bind keys to functions defined
  // anywhere in the config, and act on the current buffer.
  runHooks("after-init", lisp_null());
  // After the HELP line, so a config mistake is what the status bar shows
  // (a load error over an invalid setting).
  settingsReportProblems();
  configShowErrors();
  logInfo("ready in %lld ms (CTRL-x h l shows this log)", os_monotonic_ms() - logStartMs());

  while (!E.exit_requested) {
    editorRunLoop();
  }

  sessionStop();
  rc = E.exit_status; // (editor-abort): 1, for the program waiting on us
  editorTeardown();
  return rc;
}
