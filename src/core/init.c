#include "core/init.h"
#include "dap/breakpoints.h"
#include "builtins/builtins.h"
#include "dap/dap.h"
#include "dap/debug_ui.h"
#include "core/color.h"
#include "base/cJSON.h"
#include "lsp/completion.h"
#include "lsp/lsp_install.h"
#include "buffer/buffer.h"
#include "core/editor_op.h"
#include "ui/which_key.h"
#include "core/output.h"
#include "core/config_load.h"
#include "core/data.h"
#include "core/describe.h"
#include "core/settings.h"
#include "base/define.h"
#include "ui/file_finder.h"
#include "base/galloc.h"
#include "base/json_arena.h"
#include "core/lisp_gc.h"
#include "lisp/lisp_lib.h"
#include "core/macro.h"
#include "project/compile.h"
#include "project/packages.h"
#include "project/project.h"
#include "project/session.h"
#include "project/project_search.h"
#include "project/word_index.h"
#include "ui/split_screen.h"
#include "buffer/syntax_highlighter.h"
#include "ui/status_bar.h"
#include "core/terminal.h"
#include "os/os.h"
#include "base/utils.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/***********************************************************************************************************************
 *
 *                                                 extern definitions
 *
 **********************************************************************************************************************/

extern EditorConfig E;

static void themeSetDefaults(void);
static Lisp l_configReload(Lisp args, LispError *e, LispContext ctx);

/***********************************************************************************************************************
 *
 *                                                 functions definitions
 *
 **********************************************************************************************************************/

void registerBuiltin(const char *key_sequence, const LispCFunc f) {
  lisp_env_define(lisp_global_env(E.ctx), lisp_make_symbol(key_sequence, E.ctx),
                  lisp_make_func(f), E.ctx);
}

void initBuiltins(void) {
  // Each file of builtins*.c defines its own, next to the functions.
  builtinsCoreRegisterBuiltins();
  builtinsMoveRegisterBuiltins();
  builtinsEditRegisterBuiltins();
  builtinsBuffersRegisterBuiltins();
  builtinsLspRegisterBuiltins();
  builtinsSystemRegisterBuiltins();
  builtinsSyntaxRegisterBuiltins();
  builtinsDebugRegisterBuiltins();

  registerBuiltin("config-reload", l_configReload);
  registerBuiltin("add-package", addPackage);
  registerBuiltin("package-loaded?", packageLoaded);
  registerBuiltin("package-state", l_packageState);
  registerBuiltin("package-version", l_packageVersion);
  registerBuiltin("package-directory", l_packageDirectory);
  registerBuiltin("bundled-package-directory", l_bundledPackageDirectory);
  registerBuiltin("narval-directory", l_narvalDirectory);
  registerBuiltin("narval-version", l_narvalVersion);
  // The names before the rename from beluga, so older configs still load.
  registerBuiltin("beluga-directory", l_narvalDirectory);
  registerBuiltin("beluga-version", l_narvalVersion);
  registerBuiltin("version-compare", l_versionCompare);
  registerBuiltin("read-data-file", l_readDataFile);
  registerBuiltin("write-data-file", l_writeDataFile);
  registerBuiltin("describe-key", describeKey);
  registerBuiltin("key-bindings", keyBindings);
  registerBuiltin("describe-function", describeFunction);
  registerBuiltin("describe-variable", describeVariable);
  registerBuiltin("settings", settingsList);

  registerBuiltin("lsp-server-install", lspRegisterInstall);
  // project-root, project-list, project-trust, ... (project.c)
  projectRegisterBuiltins();
  sessionRegisterBuiltins(); // session-save, ... (session.c)
  compileRegisterBuiltins();
  statusBarRegisterBuiltins();
}

/**
 * @brief The bindings needed to fix a broken config from inside narval:
 * move around, type, save, open a file and quit.
 * @details Applied by narval --no-config, where they are all there is, and
 * otherwise only after init.lisp reported an error, and only for
 * keys the config didn't bind itself, so a config that half-loaded keeps
 * whatever it did set up. A missing init.lisp ends up with exactly these.
 */
static const char *const EMERGENCY_BINDINGS[][3] = {
    {"CTRL-x", "'(editor-set-prefix \"user\")", "no-prefix"},
    {"CTRL-g", "'(editor-set-prefix \"no-prefix\")", "*"},
    {"ARROW-UP", "'(move-cursor \"up\")", "no-prefix"},
    {"ARROW-DOWN", "'(move-cursor \"down\")", "no-prefix"},
    {"ARROW-RIGHT", "'(move-cursor \"right\")", "no-prefix"},
    {"ARROW-LEFT", "'(move-cursor \"left\")", "no-prefix"},
    {"ENTER", "editor-insert-new-line", "no-prefix"},
    {"BACKSPACE", "editor-delete-previous-char", "no-prefix"},
    {"DEL", "editor-delete-next-char", "no-prefix"},
    {"TAB", "editor-insert-tab", "no-prefix"},
    {"HOME", "move-cursor-beg-line", "no-prefix"},
    {"END", "move-cursor-end-line", "no-prefix"},
    {"CTRL-z", "editor-undo", "no-prefix"},
    {"PAGE-UP", "move-cursor-page-up", "no-prefix"},
    {"PAGE-DOWN", "move-cursor-page-down", "no-prefix"},
    {"ALT-x", "execute-command", "no-prefix"},
    {"CTRL-c", "editor-quit", "user"},
    {"CTRL-s", "editor-save", "user"},
    {"f", "editor-open-file", "user"},
    {"c", "editor-open-config", "user"},
    {"r", "config-reload", "user"},
    {"b", "editor-switch-buffer-popup", "user"},
};

static int prefixExists(const char *name) {
  int i;
  for (i = 0; i <= E.number_of_prefix; i++)
    if (strcmp(E.prefix[i].prefix_name, name) == 0)
      return 1;
  return 0;
}

static int keyBound(const char *key, const char *prefix_name) {
  const int prefix_id = find_prefix(prefix_name).prefix_id;
  int i;
  for (i = 0; i < E.number_of_keybinds; i++)
    if (E.key_binds[i].prefix_id == prefix_id &&
        strcmp(E.key_binds[i].key_sequence, key) == 0)
      return 1;
  return 0;
}

static void ensureEmergencyBindings(void) {
  char form[256];
  LispError err;
  size_t i;
  if (!prefixExists("user")) {
    err = LISP_ERROR_NONE;
    lisp_eval(lisp_read("(add-prefix \"user\")", &err, E.ctx), &err, E.ctx);
  }
  for (i = 0; i < sizeof(EMERGENCY_BINDINGS) / sizeof(EMERGENCY_BINDINGS[0]);
       i++) {
    if (keyBound(EMERGENCY_BINDINGS[i][0], EMERGENCY_BINDINGS[i][2]))
      continue;
    snprintf(form, sizeof(form), "(map-key \"%s\" %s \"%s\")",
             EMERGENCY_BINDINGS[i][0], EMERGENCY_BINDINGS[i][1],
             EMERGENCY_BINDINGS[i][2]);
    err = LISP_ERROR_NONE;
    lisp_eval(lisp_read(form, &err, E.ctx), &err, E.ctx);
  }
}

/**
 * @brief 1 when both paths name the same file (through links, ., ..).
 */
static int samePath(const char *a, const char *b) {
  char *ra;
  char *rb;
  int same;
  if (!a || !b)
    return 0;
  ra = os_realpath(a);
  rb = os_realpath(b);
  if (ra)
    os_path_to_slashes(ra);
  if (rb)
    os_path_to_slashes(rb);
  same = strcmp(ra ? ra : a, rb ? rb : b) == 0;
  gfree(ra);
  gfree(rb);
  return same;
}

/**
 * @brief Loads the default config installed with narval
 * (utilDataDir()/config/init.lisp), for when the user's init.lisp stopped
 * loading early: it couldn't be opened, or an unclosed ( or " swallowed
 * the rest of it.
 * @details Whatever the user's file did set up before it stopped stays:
 * add-package of a package it already loaded does nothing, and its
 * settings are only replaced where the default sets them too. A config
 * with a bad form here and there still loads everything else, so it gets
 * no fallback, just the errors (and the emergency bindings). Nothing
 * happens when the user's file *is* the default (no installed copy, or
 * NARVAL_HOME pointing at the source tree).
 */
static void loadDefaultConfig(void) {
  const char *data_dir = utilDataDir();
  char *path;
  OsFileInfo info;
  int read_to_end;

  if (!data_dir)
    return;
  path = utilFormat("%s/config/init.lisp", data_dir);
  if (!path)
    return;
  os_path_to_slashes(path);
  if (os_file_info(path, &info) == 0 && !samePath(path, E.init_file_path)) {
    configReportError("init.lisp didn't load completely: the default config "
                      "(%s) was loaded as well",
                      path);
    configLoadFile(path, "default config/init.lisp", &read_to_end);
  }
  gfree(path);
}

/**
 * @brief Sets up the Lisp interpreter, registers all builtins, then reads
 * and evaluates config/init.lisp.
 * @details This is the one call that actually loads the user's config:
 * evaluating init.lisp runs every top-level form in it in sequence, which
 * is what add-package's each package's own init.lisp, runs map-key/add-hook/
 * lsp-server calls, and — via whichever theme package calls
 * editor-set-theme-color — is what sets E.theme's real colors. There is no
 * separate "load the theme" step; it all happens here as a side effect of
 * evaluating Lisp. initStartupConstants(), called right after this returns,
 * only picks a handful of plain (non-color) values back out of the
 * resulting environment.
 */
static void initConfig(void) {
  char *lisp_log_path;
  char *home;
  int read_to_end;
  long long started;

  E.ctx = lisp_init();
  // In ~/.narval, not the directory narval was started from (where it
  // used to leave a lisp_log.err behind in every project). w+:
  // config_load.c reads back what the interpreter wrote here to put the
  // reason for a failing form in its error message.
  home = os_home_dir();
  lisp_log_path = home ? utilFormat("%s/.narval/lisp_log.err", home) : NULL;
  gfree(home);
  lisp_set_error_port(E.ctx, lisp_log_path ? fopen(lisp_log_path, "w+") : NULL);
  if (lisp_error_port(E.ctx))
    os_hand_back(lisp_log_path); // under sudo: still the user's file
  gfree(lisp_log_path);
  if (!lisp_error_port(E.ctx))
    lisp_set_error_port(E.ctx, tmpfile());
  lisp_lib_load(E.ctx);
  lispGcInit();
  // Init builtins lisp functions
  initBuiltins();
  // What a config reload puts the environment back to.
  configSnapshotEnv();

  if (E.no_config) {
    logInfo("started without the config (--no-config)");
    ensureEmergencyBindings();
    editorSetStatusMessage("Started without the config. CTRL-x c opens it, CTRL-x r loads it");
    return;
  }

  // Form by form: a mistake is reported (see configShowErrors(), called
  // once the first buffer is up) instead of stopping the editor, and the
  // rest of the file still loads.
  started = os_monotonic_ms();
  logInfo("loading %s", E.init_file_path);
  configLoadFile(E.init_file_path, "init.lisp", &read_to_end);
  if (!read_to_end) {
    logWarn("init.lisp didn't load to the end: loading the default config too");
    loadDefaultConfig();
  }
  if (configErrorCount() > 0)
    ensureEmergencyBindings();
  if (configErrorCount() > 0)
    logWarn("config loaded in %lld ms with %d error(s)", os_monotonic_ms() - started,
            configErrorCount());
  else
    logInfo("config loaded in %lld ms", os_monotonic_ms() - started);
}

/**
 * @brief Reads the settings (LSP, LINE-NUMBERS, WHICH-KEY, TAB-LENGTH, ...)
 * out of the Lisp environment initConfig() just finished loading, into
 * E.constantes — see the table in settings.c.
 * @details Despite the historical name this doesn't touch theme *colors*
 * at all — those are set directly onto E.theme by the editor-set-theme-color
 * builtin, called as a side effect of evaluating config/init.lisp inside
 * initConfig() (whichever theme package it add-package's — "theme-dark",
 * "theme-light", or a user's own — calls editor-set-theme-color while its
 * own init.lisp loads). initEditor() seeds E.theme with a hardcoded
 * fallback before initConfig() runs, so there's always a valid theme even
 * if no package sets one. Must run after initConfig(): it looks up symbols
 * (LSP, TAB-LENGTH, ...) that only exist once init.lisp has been evaluated.
 */
static void initStartupConstants(void) {
  settingsLoad();
  logInfo("language servers %s", E.constantes.LSP ? "on" : "off (LSP is #f)");
  E.global_constantes = E.constantes;
}

// ─── Reloading the config ────────────────────────────────────────────────────

static void (*s_reload_listener)(void) = NULL;
static int s_reload_pending = 0;

void editorSetConfigReloadListener(void (*listener)(void)) { s_reload_listener = listener; }

void editorRequestConfigReload(void) { s_reload_pending = 1; }

void editorRunPendingConfigReload(void) {
  if (!s_reload_pending)
    return;
  s_reload_pending = 0;
  editorReloadConfig();
}

/**
 * @brief The prefixes initEditor() makes itself (ids 0 to 3), as it makes
 * them: what the table goes back to before init.lisp adds its own.
 */
static void resetPrefixes(void) {
  E.number_of_prefix = 3;
  E.prefix[0].sticky = 0;
  E.prefix[1].sticky = 1;
  E.prefix[2].sticky = 0;
  E.prefix[3].sticky = 1;
}

/**
 * @brief Forgets everything the config set up, back to what initEditor()
 * has before init.lisp runs: the Lisp globals, key bindings and prefixes,
 * hooks, language servers and their install recipes, debug adapters,
 * syntax rules, the status bar layout, project markers, the loaded
 * packages and the theme.
 */
static void forgetConfig(void) {
  keyBindsClear();
  resetPrefixes();
  E.prefix_state = 0;
  lspServersClear();
  lspInstallClearRecipes();
  dapClearAdapters();
  languagesClear();
  syntaxFreeCommentWords();
  statusBarReset();
  projectClearMarkers();
  packagesFree();
  themeSetDefaults();
}

int editorReloadConfig(void) {
  char prefix_name[64];
  long long started = os_monotonic_ms();
  int read_to_end;
  int errors;
  int i;
  Buffer *buf;

  // The prefix the editor is in (a sidebar's sticky one, say): looked up
  // again by name afterwards, as the config may number them differently.
  snprintf(prefix_name, sizeof(prefix_name), "%s",
           E.prefix_state >= 0 && E.prefix_state <= E.number_of_prefix
               ? E.prefix[E.prefix_state].prefix_name
               : "no-prefix");

  logInfo("reloading %s", E.init_file_path);
  configErrorsFree();
  if (configRestoreEnv() != 0) {
    editorSetStatusMessage("Config reload: not available before the config has loaded once");
    return -1;
  }
  forgetConfig();

  // Errors are gathered and shown once, at the end.
  configSetQuiet(1);
  configLoadFile(E.init_file_path, "init.lisp", &read_to_end);
  if (!read_to_end)
    loadDefaultConfig();
  if (configErrorCount() > 0)
    ensureEmergencyBindings();
  configSetQuiet(0);
  errors = configErrorCount();

  initStartupConstants();
  projectReloadConfigs();
  E.quit_times_buffer = E.constantes.QUIT_TIMES;

  E.prefix_state = find_prefix(prefix_name).prefix_id;
  whichKeyInvalidate();
  // Syntax rules may have changed under every open buffer.
  buf = E.buffers;
  for (i = 0; buf && i < E.number_of_buffer; i++, buf = buf->next)
    syntaxHighlighterInvalidateAfter(buf, 0);
  // narval-gui's font (GUI-FONT, GUI-FONT-SIZE).
  if (s_reload_listener)
    s_reload_listener();
  editorFreeScreenCache(); // the theme may be another: redraw everything

  runHooks("config-reloaded", lisp_null());

  if (errors > 0) {
    logWarn("config reloaded in %lld ms with %d error(s)", os_monotonic_ms() - started, errors);
    configShowErrors();
  } else {
    logInfo("config reloaded in %lld ms", os_monotonic_ms() - started);
    // (editorSetStatusMessage() has no %lld.)
    editorSetStatusMessage("Config reloaded (%d ms)", (int)(os_monotonic_ms() - started));
    settingsReportProblems();
  }
  return errors;
}

/**
 * @brief Lisp function: (config-reload) — reloads init.lisp and every
 * package once the current command has finished.
 * @details Deferred to the run loop (editorRunPendingConfigReload()): the
 * reload frees the key bindings, and the one being run is among them.
 * @return #t
 */
static Lisp l_configReload(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  editorRequestConfigReload();
  editorSetStatusMessage("Reloading the config...");
  return lisp_true();
}

/**
 * @brief cJSON's allocation hooks: its nodes and printed strings go through
 * galloc, so they show up in the memory inspector and the exit report like
 * everything else (a language server's messages are parsed into an arena
 * instead, see base/json_arena.h). cJSON_InitHooks() with a non-malloc
 * allocator drops realloc, so cJSON's print buffers grow by allocate + copy
 * + free.
 */
static void initJsonHooks(void) { jsonHooksInstall(); }

/**
 * @brief A galloc'd copy of a fallback theme color, so that every color in
 * E.theme can be freed, whether a theme package replaced it or not.
 */
static char *themeColor(const char *ansi) {
  char *copy = galloc(strlen(ansi) + 1);
  if (copy)
    strcpy(copy, ansi);
  return copy;
}

/**
 * @brief Sets every theme color to the fallback palette (the old hardcoded
 * "dark" one), freeing whatever was there. initEditor() and a config
 * reload start from it; a theme package then overwrites it.
 */
static void themeSetDefaults(void) {
  char **slot = &E.theme.BACKGROUND_COLOR;
  int i;
  for (i = 0; i < THEME_COLOR_COUNT; ++i) {
    gfree(slot[i]); // NULL before the first call (E is zeroed)
    slot[i] = NULL;
  }
  E.theme.BACKGROUND_COLOR = themeColor(ANSI_BG_RGB(40, 44, 52));
  E.theme.LINE_CURSOR_BACKGROUND = themeColor(ANSI_BG_RGB(60, 64, 72));
  E.theme.COLOR_KEYWORD = themeColor(ANSI_FG_RGB(198, 120, 221));
  E.theme.COLOR_TYPE = themeColor(ANSI_FG_RGB(97, 175, 239));
  E.theme.COLOR_STRING = themeColor(ANSI_FG_RGB(152, 195, 121));
  E.theme.COLOR_COMMENT = themeColor(ANSI_FG_RGB(92, 99, 112));
  E.theme.COLOR_NUMBER = themeColor(ANSI_FG_RGB(209, 154, 102));
  E.theme.COLOR_DEFAULT = themeColor(ANSI_FG_RGB(171, 178, 191));
  E.theme.COLOR_ADDED = themeColor(ANSI_FG_RGB(152, 195, 121));
  E.theme.COLOR_REMOVED = themeColor(ANSI_FG_RGB(224, 108, 117));
  E.theme.DEBUG_LINE_BACKGROUND = themeColor(ANSI_BG_RGB(77, 68, 38));
  E.theme.STATUS_BAR_FG = themeColor(ANSI_FG_RGB(171, 178, 191));
  E.theme.STATUS_BAR_BG = themeColor(ANSI_BG_RGB(33, 37, 43));
  E.theme.STATUS_ACCENT_FG = themeColor(ANSI_FG_RGB(40, 44, 52));
  E.theme.STATUS_ACCENT_BG = themeColor(ANSI_BG_RGB(97, 175, 239));
  E.theme.COLOR_FUNCTION = themeColor(ANSI_FG_RGB(230, 200, 130));
  E.theme.COLOR_PARAMETER = themeColor(ANSI_FG_RGB(224, 160, 150));
  E.theme.COLOR_PROPERTY = themeColor(ANSI_FG_RGB(86, 182, 194));
  E.theme.COLOR_CONSTANT = themeColor(ANSI_FG_RGB(220, 140, 90));
  E.theme.HIGHLIGHT_BACKGROUND = themeColor(ANSI_BG_RGB(62, 74, 98));
  E.theme.HIGHLIGHT_WRITE_BACKGROUND = themeColor(ANSI_BG_RGB(92, 72, 72));
}

/**
 * @brief Init all editor variable
 * @note Dynamic allocation for :\n
 *   - E.status_msg \n
 *   - E.prefix
 *   - E.panes.layout (via SplitScreenInit)
 */
/**
 * @brief Breakpoints outlive the editor: ~/.narval/breakpoints holds every
 * project's, and each debug session gets those of its own project.
 */
static void initBreakpointStore(void) {
  char path[OS_PATH_MAX];
  const char *dir = utilNarvalDir();
  if (!dir)
    return;
  snprintf(path, sizeof(path), "%s/breakpoints", dir);
  breakpointsSetStore(path);
}

/**
 * @brief Copies one file of an installed narval's data into ~/.narval,
 * unless it's there already: never overwrites what the user has.
 */
static void seedFile(const char *data_dir, const char *from, const char *to) {
  OsFileInfo info;
  char err[256];
  char parent[OS_PATH_MAX];
  char *src = utilFormat("%s/%s", data_dir, from);
  char *dest = utilFormat("%s/%s", utilNarvalDir(), to);
  const char *sources[1];

  if (src && dest && os_file_info(dest, &info) != 0 && os_file_info(src, &info) == 0) {
    utilDirname(dest, parent, sizeof(parent));
    sources[0] = src;
    if (os_mkdirs(parent, err, sizeof(err)) != 0 ||
        os_copy_tree(sources, 1, dest, err, sizeof(err)) != 0)
      logWarn("couldn't create %s from %s: %s", dest, src, err);
  }
  gfree(src);
  gfree(dest);
}

/**
 * @brief A narval installed by a package manager (Homebrew, winget, a
 * .deb, ...) gets no install.sh to set up ~/.narval, so its first start
 * does it: the default config/init.lisp, a personal-config to edit and the
 * splash screen, each only when missing. The bundled packages are not
 * copied: add-package finds them in the install itself (utilDataDir()), so
 * they stay in step with the editor through upgrades, and a copy in
 * ~/.narval/packages still wins.
 */
static void seedUserDir(void) {
  const char *data_dir = utilDataDir();
  if (!data_dir || !utilNarvalDir())
    return;
  seedFile(data_dir, "config/init.lisp", "config/init.lisp");
  seedFile(data_dir, "config/personal-config.lisp", "packages/personal-config/init.lisp");
  seedFile(data_dir, "assets/narval.txt", "assets/narval.txt");
  os_hand_back(utilNarvalDir()); // a first start under sudo: the user's
}

void initEditor() {
  char *home;
  EditorPane *active = NULL;

  // Before anything can build a cJSON object (the LSP client, later on).
  initJsonHooks();

  // No terminal to ask in batch mode (and asking writes to stdout).
  if (E.batch || getWindowSize(&E.screenrows, &E.screencols) == -1) {
    E.screencols = 80;
    E.screenrows = 24;
    //    die("getWindowSize");
  }
  appDebug("screen %d rows x %d columns", E.screenrows, E.screencols);
  E.screenrows -= 2;

  // Init graphics variables
  splitScreenInit();
  active = splitScreenGetActivePane();
  E.cursor_x = 0;
  E.cursor_y = 0;

  active->cursor_x = 0;
  active->cursor_y = 0;
  active->origin_x = 0;
  active->origin_y = 0;
  active->width = E.screencols;
  active->height = E.screenrows;

  home = os_home_dir();
  if (!home) {
    die("HOME environment variable not set");
  }
  gfree(home);

  seedUserDir();
  E.init_file_path = utilFormat("%s/config/init.lisp", utilNarvalDir());
  if (!E.init_file_path) {
    die("out of memory");
  }

  E.status_msg_time = 0;
  E.status_msg = gcalloc(PATH_MAX, sizeof(Utf8Char));
  // E.buffers is the head of a circular doubly-linked list, built up node
  // by node in bufferCreate() — NULL/0 means no buffers open yet.
  E.buffers = NULL;
  E.number_of_buffer = 0;
  // Key binds
  E.number_of_keybinds = 0;
  // Hooks — must be zeroed before initConfig() runs, since init.lisp itself
  // may call add-hook while being loaded
  E.hooks = NULL;
  E.number_of_hooks = 0;
  // Same reasoning: init.lisp calls lsp-server while loading
  E.lsp_servers = NULL;
  E.number_of_lsp_servers = 0;
  // ...and syntax-define-language, from every language package
  E.languages = NULL;
  E.number_of_languages = 0;
  E.number_of_prefix = 0;

  // "no-prefix" MUST stay id 0 — every hardcoded `E.prefix_state = 0`
  // reset scattered across the codebase (buffer.c, input.c,
  // project_search.c, split_screen.c, which_key.c) assumes id 0 means
  // "no-prefix" rather than looking it up by name each time. Put any new
  // built-in prefix (like "*" below) after the existing ones instead of
  // renumbering these.
  E.prefix = (struct prefix_t *)galloc(sizeof(struct prefix_t) * 4);
  E.prefix[0].prefix_id = 0;
  E.prefix[0].sticky = 0;
  sprintf(E.prefix[0].prefix_name, "no-prefix");

  // "search" is registered here rather than left to init.lisp because the
  // search results buffer switches to it from C the moment results are
  // shown. A config predating this feature would leave find_prefix()
  // returning -1 there, so the buffer would come up under whatever prefix
  // happened to be active — with ENTER meaning something else entirely.
  // Sticky, so arrow keys can walk the result list without dropping out
  // after the first press.
  E.prefix[1].prefix_id = 1;
  E.prefix[1].sticky = 1;
  sprintf(E.prefix[1].prefix_name, "search");

  // "*" is the global prefix: STAR_PREFIX in input.c matches a keybind
  // registered under it regardless of E.prefix_state, so e.g. CTRL-g can
  // reset to no-prefix from inside any other prefix with one binding
  // instead of one per prefix. Its own id is never assigned to
  // E.prefix_state — nothing ever "enters" the global prefix — so unlike
  // "no-prefix" and "search" above, no other code depends on this
  // particular index; it just has to not collide with them.
  E.number_of_prefix = 2;
  E.prefix[2].prefix_id = 2;
  E.prefix[2].sticky = 0;
  sprintf(E.prefix[2].prefix_name, "*");

  // "memory" is registered here for the same reason "search" is: the
  // memory-inspector buffer (debug builds only, see memory_inspector.c)
  // switches to it from C the instant it's shown. Reserved unconditionally
  // (not #ifdef APP_DEBUG) so the prefix ids after it stay stable
  // regardless of build type. Sticky, so arrow keys/refresh don't drop
  // back out after one keystroke.
  E.number_of_prefix = 3;
  E.prefix[3].prefix_id = 3;
  E.prefix[3].sticky = 1;
  sprintf(E.prefix[3].prefix_name, "memory");

  E.prefix_state = 0;
  E.prompt_input = NULL;
  E.prompt_is_command = 0;
  E.prompt_matches = NULL;
  E.prompt_match_count = 0;
  E.prompt_match_selected = -1;
  E.exit_requested = 0;
  E.exit_status = 0;

  // Fallback theme (the old hardcoded "dark" palette), live before
  // initConfig() runs — a theme package's editor-set-theme-color calls
  // overwrite these during config load, but there's always something
  // valid in E.theme even if no theme package is installed/loaded.
  themeSetDefaults();

  E.projects = NULL;
  E.number_of_projects = 0;
  E.current_project = -1;

  E.initialized = 0;
  initConfig();
  E.initialized = 1;
  initStartupConstants();
  // After init.lisp (which may add project markers) and its settings,
  // which projects without a config of their own keep.
  projectInit();
  initBreakpointStore();
  // Clients are created per server, the first time a matching file is
  // opened (bufferMaybeStartLsp()).
  E.number_of_lsp_clients = 0;

  E.quit_times_buffer = E.constantes.QUIT_TIMES;
}

void deInitEditor() {
  int i;
  char **temp;
  // free EditorPane
  gfree(E.layout.panes);

  // free status_msg
  gfree(E.status_msg);

  // free init_file_path
  gfree(E.init_file_path);

  packagesFree();

  // free prefix
  gfree(E.prefix);

  // free the project-search result list
  projectSearchFree();
  wordIndexReset();

  // the build runner: ends a running command, frees its errors
  compileFree();

  // The debug session ends before the Lisp interpreter does.
  dapFree();
  debugBuiltinsFree();
  breakpointsFree();
  debugUiFree();

  // write back ~/.narval/projects, then free the list
  projectFree();

  // free the fuzzy file finder's path snapshot
  fileFinderClose();

  // free syntax-highlighter language registrations (each has its own
  // separately-allocated word list)
  for (i = 0; i < E.number_of_languages; i++)
    gfree(E.languages[i].words);
  gfree(E.languages);
  syntaxFreeCommentWords();

  // free the keyboard macro
  macroFree();

  // Shut every LSP server down before freeing any client: shutting one
  // down looks up which client each buffer belongs to, which walks all of
  // them.
  for (i = 0; i < E.number_of_lsp_clients; i++)
    lspShutdown(E.lsp_clients[i]);
  for (i = 0; i < E.number_of_lsp_clients; i++)
    lspCleanup(E.lsp_clients[i]);
  E.number_of_lsp_clients = 0;

  temp = &E.theme.BACKGROUND_COLOR;
  for (i = 0; i < THEME_COLOR_COUNT; ++i) {
    gfree(*(temp + i));
  }

  configErrorsFree();

  // free config
  fclose(lisp_error_port(E.ctx));

  lisp_shutdown(E.ctx);

  // Last: everything above may still log.
  debugLogFree();
}
