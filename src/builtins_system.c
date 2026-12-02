/**
 * @file builtins_system.c
 * @brief Lisp builtins for the world outside the editor
 * @details Files and paths, processes and the shell, string helpers, the debug log
 * and, in an APP_DEBUG build, the memory inspector. What a file-manager package
 * such as dired needs is here.
 */

#include "../include/builtins.h"
#include "../include/async_process.h"
#include "../include/debug_log.h"
#include "../include/debug_view.h"
#include "../include/define.h"
#include "../include/editor_op.h"
#include "../include/galloc.h"
#include "../include/memory_inspector.h"
#include "../include/os.h"
#include "../include/project_files.h"
#include "../include/subprocess.h"
#include "../include/utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/***********************************************************************************************************************
 *
 *                                                 functions definitions
 *
 **********************************************************************************************************************/

// ─── Directory listing / scratch buffers (file explorer, tree dump, ...) ────

/**
 * @brief Lisp function returning the process's actual current working
 * directory (via getcwd(), not the possibly-stale $PWD env var)
 * @details (editor-pwd) — the fallback when there is no current project
 * (project-root is ""), for the file explorer, dired and the tree dump.
 * @param args Lisp arguments (unused)
 * @return Lisp string, or "" if getcwd() fails
 */
Lisp editorPwd(Lisp args, LispError *e, LispContext ctx) {
  char *cwd = editorGetCwd();
  Lisp result = lisp_make_string2(cwd ? cwd : "", ctx);
  (void)args;
  (void)e;
  gfree(cwd);
  return result;
}

/**
 * @brief Lisp function to list a directory's entries
 * @details (list-directory path) — returns a list of (name . is-dir)
 * pairs, one per entry, excluding "." and "..". Order is whatever
 * readdir() gives (filesystem-dependent, not sorted) — sort in Lisp if
 * you need a stable order. Returns '() for a path that doesn't exist or
 * isn't a directory.
 * @param args Lisp list of 1 argument: (path)
 * @return Lisp list of (name . is-dir) pairs
 */
Lisp listDirectory(const Lisp args, LispError *e, LispContext ctx) {
  const char *path = lisp_string(lisp_car(args));
  int count = 0;
  OsDirEntry *entries = os_list_dir(path, &count);
  Lisp result = lisp_null();
  int i;
  (void)e;
  if (!entries)
    return result;
  for (i = 0; i < count; i++)
    result = lisp_cons(lisp_cons(lisp_make_string2(entries[i].name, ctx),
                                 lisp_make_bool(entries[i].is_dir), ctx),
                       result, ctx);
  os_free_dir(entries, count);
  return result;
}

// The level named by the first argument, `fallback` when there is none,
// -1 when it names no level.
static int levelArg(Lisp args, const int fallback) {
  if (!lisp_is_pair(args) || lisp_is_null(lisp_car(args)))
    return fallback;
  if (lisp_type(lisp_car(args)) == LISP_STRING)
    return logLevelFromName(lisp_string(lisp_car(args)));
  if (lisp_type(lisp_car(args)) == LISP_SYMBOL)
    return logLevelFromName(lisp_symbol_string(lisp_car(args)));
  return -1;
}

/**
 * @brief Lisp function: (debug-log ["level"]) — opens *debug-log*
 * @details Everything narval logged since it started (config errors,
 * packages, language servers, debug adapters, ...), following new lines
 * as they come. "level" ("error", "warn", "info", "debug", the default)
 * is the least important level shown.
 */
Lisp l_debugLog(Lisp args, LispError *e, LispContext ctx) {
  const int level = levelArg(args, LOG_DEBUG);
  (void)ctx;
  if (level < 0) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  debugLogOpen((LogLevel)level);
  return lisp_null();
}

/**
 * @brief Lisp function: (debug-log-level) — in *debug-log*, shows one
 * level less (debug, info, warn, error, then debug again).
 */
Lisp l_debugLogLevel(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  debugLogCycleLevel();
  return lisp_null();
}

/**
 * @brief Lisp function: (debug-log-clear) — forgets what was logged so far.
 */
Lisp l_debugLogClear(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  debugLogClearBuffer();
  return lisp_null();
}

/**
 * @brief Lisp function: (log-message "text" ["level"]) — adds a line to
 * *debug-log* (and debug.log), at "info" unless told otherwise. For a
 * package or a hook to say what it did.
 */
Lisp l_logMessage(Lisp args, LispError *e, LispContext ctx) {
  int level;
  (void)ctx;
  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  level = levelArg(lisp_cdr(args), LOG_INFO);
  if (level < 0) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  logMessage((LogLevel)level, "%s", lisp_string(lisp_car(args)));
  return lisp_null();
}

/**
 * @brief Lisp predicate reporting whether this binary was built with
 * APP_DEBUG (install.sh --debug)
 * @details (app-debug?) — always registered regardless of build type, so
 * config/init.lisp can gate debug-only setup (e.g. the memory inspector)
 * on it with a plain (if (app-debug?) ...) instead of referencing a
 * builtin that might not exist in a release build.
 * @param args Lisp arguments (unused)
 * @return #t under APP_DEBUG, #f otherwise
 */
Lisp l_appDebugP(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
#ifdef APP_DEBUG
  return lisp_true();
#else
  return lisp_false();
#endif
}

/***********************************************************************************************************************
 *
 * Filesystem & process primitives — what a file-manager package (dired)
 * needs on top of list-directory: per-file metadata, a way to run
 * rm/mv/cp/mkdir without a shell, path expansion, and control over its
 * own buffer's keymap and the status line.
 *
 **********************************************************************************************************************/

/**
 * @brief Collapses "." / ".." / repeated slashes in an absolute path,
 * lexically — the path doesn't have to exist (a rename or mkdir target
 * usually doesn't yet), so realpath() isn't an option.
 * @param in Absolute path (starting with '/', or on Windows with a drive
 * letter: "C:/...")
 * @param out Receives the normalized path, never empty ("/" at minimum,
 * "C:/" on Windows)
 */
static void normalizePath(const char *in, char *out, const size_t out_size) {
  size_t len = 0;
  size_t root = 0; // a drive prefix ("C:") is kept, and ".." stops at it
  const char *seg = in;
  const char *end;
  size_t seg_len;

  out[0] = '\0';
  root = (size_t)os_path_drive_length(in);
  if (root > 0 && out_size > root + 1) {
    memcpy(out, in, root);
    out[root] = '\0';
    len = root;
    seg = in + root;
  }
  while (*seg) {
    while (*seg == '/')
      seg++;
    end = seg;
    while (*end && *end != '/')
      end++;
    seg_len = (size_t)(end - seg);

    if (seg_len == 0 || (seg_len == 1 && seg[0] == '.')) {
      // empty (trailing slash) or "." — nothing to add
    } else if (seg_len == 2 && seg[0] == '.' && seg[1] == '.') {
      while (len > root && out[len - 1] != '/')
        len--;
      if (len > root)
        len--; // drop the slash too
      out[len] = '\0';
    } else if (len + 1 + seg_len + 1 <= out_size) {
      out[len++] = '/';
      memcpy(out + len, seg, seg_len);
      len += seg_len;
      out[len] = '\0';
    }
    seg = end;
  }
  if (len == root && out_size >= root + 2) {
    out[root] = '/';
    out[root + 1] = '\0';
  }
}

/**
 * @brief Lisp function: make a path absolute
 * @details (expand-path path [base-dir]) — expands a leading "~" to $HOME,
 * resolves a relative path against base-dir (default: the working
 * directory), and collapses "." and ".." lexically. The path doesn't have
 * to exist.
 * @return Lisp string: the absolute path
 */
Lisp l_expandPath(Lisp args, LispError *e, LispContext ctx) {
  const char *path;
  const char *base = NULL;
  char *home;
  char *cwd = NULL;
  char joined[PATH_MAX * 2];
  char out[PATH_MAX];

  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  path = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_STRING)
    base = lisp_string(lisp_car(args));

  home = (path[0] == '~' && (path[1] == '/' || path[1] == '\0')) ? os_home_dir() : NULL;
  if (home) {
    snprintf(joined, sizeof(joined), "%s/%s", home, path + 1);
  } else if (os_path_is_absolute(path)) {
    snprintf(joined, sizeof(joined), "%s", path);
  } else {
    if (!base || base[0] == '\0') {
      cwd = editorGetCwd();
      base = cwd ? cwd : "/";
    }
    snprintf(joined, sizeof(joined), "%s/%s", base, path);
  }
  gfree(cwd);
  gfree(home);

  os_path_to_slashes(joined); // "C:\\dir\\file" typed the Windows way
  normalizePath(joined, out, sizeof(out));
  return lisp_make_string2(out, ctx);
}

/**
 * @brief Lisp function: metadata for one path
 * @details (file-attributes path) — returns #f if the path doesn't exist,
 * otherwise the list
 *   (is-dir is-link size mtime "mode" "date" "link-target")
 * `is-link` and `mode`/`size` describe the path itself (not what a link
 * points to), while `is-dir` follows a link, so a link to a directory can
 * be entered. `mtime` is seconds since the epoch, for sorting; `date` is
 * formatted the way `ls -l` does it ("Sep 28 14:02" within the last six
 * months, "Sep 28  2025" otherwise). `link-target` is "" unless is-link.
 */
Lisp l_fileAttributes(Lisp args, LispError *e, LispContext ctx) {
  static const char *const months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  const char *path;
  OsFileInfo info;
  char date[32];
  time_t now;
  time_t mtime;
  const struct tm *tm;
  Lisp fields[7];

  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  path = lisp_string(lisp_car(args));
  if (os_file_info(path, &info) != 0)
    return lisp_false();

  now = time(NULL);
  mtime = (time_t)info.mtime;
  tm = localtime(&mtime);
  date[0] = '\0';
  if (tm) {
    // Same six-month cutoff ls uses to switch from time-of-day to year.
    // Built by hand: strftime's %e (space-padded day) isn't standard C.
    if (mtime > now - 15778476 && mtime <= now + 3600)
      snprintf(date, sizeof(date), "%s %2d %02d:%02d", months[tm->tm_mon % 12],
               tm->tm_mday, tm->tm_hour, tm->tm_min);
    else
      snprintf(date, sizeof(date), "%s %2d  %d", months[tm->tm_mon % 12], tm->tm_mday,
               tm->tm_year + 1900);
  }

  fields[0] = lisp_make_bool(info.is_dir);
  fields[1] = lisp_make_bool(info.is_link);
  fields[2] = lisp_make_int((LispInt)info.size);
  fields[3] = lisp_make_int((LispInt)info.mtime);
  fields[4] = lisp_make_string2(info.mode, ctx);
  fields[5] = lisp_make_string2(date, ctx);
  fields[6] = lisp_make_string2(info.link_target, ctx);
  return lisp_make_list2(fields, 7, ctx);
}

/**
 * @brief Lisp function: run a program and capture its output
 * @details (process-run "program" "arg" ...) — runs the program directly
 * (searched on PATH), **not** through a shell: every argument reaches it
 * verbatim, so file names with spaces or quotes need no escaping. stdout
 * and stderr are captured together; stdin is empty.
 * Blocks the editor until the program exits, up to 60 seconds (then it's
 * killed), keeping at most 1 MiB of output. A number before the program,
 * (process-run 300000 "git" "clone" ...), is a longer (or shorter) limit
 * in milliseconds.
 * @return (exit-code . "output"): exit-code 0 on success, 127 if the
 * program couldn't be run, -1 if it was killed; output with trailing
 * newlines stripped, "" if none.
 */
/**
 * @brief Lisp function: which platform the editor runs on
 * @details (system-type) — "windows", "darwin" (macOS), "linux", or
 * "unix" for anything else.
 * @return Lisp string
 */
Lisp l_systemType(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  return lisp_make_string2(os_name(), ctx);
}

/**
 * @brief Lisp function: quote a string for shell-run
 * @details (shell-quote "it's") — one literal word for the platform's
 * shell: 'it'\''s' for sh, 'it''s' for PowerShell.
 * @return Lisp string
 */
Lisp l_shellQuote(Lisp args, LispError *e, LispContext ctx) {
  char *quoted;
  Lisp result;
  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  quoted = os_shell_quote(lisp_string(lisp_car(args)));
  if (!quoted)
    return lisp_null();
  result = lisp_make_string2(quoted, ctx);
  gfree(quoted);
  return result;
}

/**
 * @brief Lisp function: run a shell command and capture its output
 * @details (shell-run "command" [dir]) — like process-run, but through the
 * platform's shell: /bin/sh -c on Unix, PowerShell on Windows (pwsh if
 * installed), from `dir` if given. Same contract: stdout and stderr
 * together, stdin empty, a 60s deadline, and (exit-code . "output").
 * @return Lisp pair (exit-code . output)
 */
Lisp l_shellRun(Lisp args, LispError *e, LispContext ctx) {
  const char *command;
  const char *dir = NULL;
  char **argv;
  char *out;
  int status;
  Lisp result;

  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  command = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_STRING)
    dir = lisp_string(lisp_car(args));

  argv = os_shell_argv(command);
  if (!argv)
    return lisp_null();
  out = runArgvCaptureIn(argv, dir, 60000, 1 << 20, &status);
  os_free_argv(argv);

  result = lisp_cons(lisp_make_int(status), lisp_make_string2(out ? out : "", ctx), ctx);
  gfree(out);
  return result;
}

/**
 * @brief (code . message) for the file-operation builtins below — the
 * same shape as process-run's (exit-code . output): 0 and "" on success.
 */
static Lisp fileOpResult(const int rc, const char *message, LispContext ctx) {
  return lisp_cons(lisp_make_int(rc == 0 ? 0 : 1), lisp_make_string2(rc == 0 ? "" : message, ctx),
                   ctx);
}

/**
 * @brief The strings of a Lisp list, as a galloc'd NULL-terminated array
 * (NULL on a non-string element).
 */
static const char **stringList(Lisp list, int *count) {
  Lisp it;
  const char **out;
  int n = 0;
  for (it = list; lisp_is_pair(it); it = lisp_cdr(it)) {
    if (lisp_type(lisp_car(it)) != LISP_STRING)
      return NULL;
    n++;
  }
  out = galloc((size_t)(n + 1) * sizeof(char *));
  if (!out)
    return NULL;
  n = 0;
  for (it = list; lisp_is_pair(it); it = lisp_cdr(it))
    out[n++] = lisp_string(lisp_car(it));
  out[n] = NULL;
  *count = n;
  return out;
}

/**
 * @brief Lisp function: delete a file or a directory tree
 * @details (delete-path "path") — permanently, like rm -rf; a symbolic
 * link is removed, not followed. Returns (0 . "") or (1 . "reason").
 */
Lisp l_deletePath(Lisp args, LispError *e, LispContext ctx) {
  char err[512];
  int rc;
  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  rc = os_delete_tree(lisp_string(lisp_car(args)), err, sizeof(err));
  return fileOpResult(rc, err, ctx);
}

/**
 * @brief move-paths / copy-paths: (op '("src" ...) "dest").
 */
static Lisp transferPaths(const int move, Lisp args, LispError *e, LispContext ctx) {
  const char **paths;
  const char *dest;
  char err[512];
  int count = 0;
  int rc;
  if (!lisp_is_pair(args) || !lisp_is_pair(lisp_cdr(args)) ||
      lisp_type(lisp_car(lisp_cdr(args))) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  paths = stringList(lisp_car(args), &count);
  if (!paths) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  dest = lisp_string(lisp_car(lisp_cdr(args)));
  rc = move ? os_move(paths, count, dest, err, sizeof(err))
            : os_copy_tree(paths, count, dest, err, sizeof(err));
  gfree(paths);
  return fileOpResult(rc, err, ctx);
}

/**
 * @brief Lisp function: move or rename, like mv
 * @details (move-paths '("a" "b") "dest") — into dest when it's an
 * existing directory, else (one source) renamed to dest.
 */
Lisp l_movePaths(Lisp args, LispError *e, LispContext ctx) {
  return transferPaths(1, args, e, ctx);
}

/**
 * @brief Lisp function: copy, like cp -R
 * @details (copy-paths '("a" "dir") "dest") — directories recursively.
 */
Lisp l_copyPaths(Lisp args, LispError *e, LispContext ctx) {
  return transferPaths(0, args, e, ctx);
}

/**
 * @brief Lisp function: create a directory and its parents
 * @details (make-directories "a/b/c") — like mkdir -p.
 */
Lisp l_makeDirectories(Lisp args, LispError *e, LispContext ctx) {
  char err[512];
  int rc;
  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  rc = os_mkdirs(lisp_string(lisp_car(args)), err, sizeof(err));
  return fileOpResult(rc, err, ctx);
}

Lisp l_processRun(Lisp args, LispError *e, LispContext ctx) {
  Lisp it;
  int argc = 0;
  int i;
  char **argv;
  char *out;
  int status;
  long timeout_ms = 60000;
  Lisp result;

  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_INT) {
    timeout_ms = (long)lisp_int(lisp_car(args));
    args = lisp_cdr(args);
  }
  for (it = args; lisp_is_pair(it); it = lisp_cdr(it)) {
    if (lisp_type(lisp_car(it)) != LISP_STRING) {
      *e = LISP_ERROR_ARG_TYPE;
      return lisp_null();
    }
    argc++;
  }
  if (argc == 0) {
    *e = LISP_ERROR_TOO_FEW_ARGS;
    return lisp_null();
  }

  argv = galloc((size_t)(argc + 1) * sizeof(char *));
  if (!argv)
    return lisp_null();
  i = 0;
  for (it = args; lisp_is_pair(it); it = lisp_cdr(it))
    argv[i++] = (char *)lisp_string(lisp_car(it));
  argv[argc] = NULL;

  out = runArgvCapture(argv, timeout_ms, 1 << 20, &status);
  gfree(argv);

  result = lisp_cons(lisp_make_int(status),
                     lisp_make_string2(out ? out : "", ctx), ctx);
  gfree(out);
  return result;
}

/**
 * @brief Lisp function: run a program in the background
 * @details (process-start callback "program" "arg" ...) — like process-run
 * (no shell, stdout+stderr captured, stdin empty), but returns at once;
 * `callback` is called later, from the main loop, with the same
 * (exit-code . "output") pair once the program exits. The program has no
 * controlling terminal, so anything that would prompt for a password fails
 * instead (see async_process.h). At most 16 run at a time.
 * @return the process id (>= 0), or #f if it couldn't be started
 */
Lisp l_processStart(Lisp args, LispError *e, LispContext ctx) {
  Lisp callback;
  Lisp it;
  int argc = 0;
  int i;
  char **argv;
  int id;
  (void)ctx;

  if (!lisp_is_pair(args)) {
    *e = LISP_ERROR_TOO_FEW_ARGS;
    return lisp_null();
  }
  callback = lisp_car(args);
  args = lisp_cdr(args);
  for (it = args; lisp_is_pair(it); it = lisp_cdr(it)) {
    if (lisp_type(lisp_car(it)) != LISP_STRING) {
      *e = LISP_ERROR_ARG_TYPE;
      return lisp_null();
    }
    argc++;
  }
  if (argc == 0) {
    *e = LISP_ERROR_TOO_FEW_ARGS;
    return lisp_null();
  }

  argv = galloc((size_t)(argc + 1) * sizeof(char *));
  if (!argv)
    return lisp_false();
  i = 0;
  for (it = args; lisp_is_pair(it); it = lisp_cdr(it))
    argv[i++] = (char *)lisp_string(lisp_car(it));
  argv[argc] = NULL;

  id = asyncProcessStart(argv, callback);
  gfree(argv);
  return id >= 0 ? lisp_make_int(id) : lisp_false();
}

/**
 * @brief Lisp function: a file's text
 * @details (read-file "path" [max-bytes]) — the whole file as a string
 * (up to `max-bytes`, 4 MiB by default: the rest is left out), or #f if
 * it can't be read. For text files: reading stops at a NUL byte.
 * @return Lisp string, or #f
 */
Lisp l_readFile(Lisp args, LispError *e, LispContext ctx) {
  long max = 4L << 20;
  FILE *f;
  char *text;
  size_t n;
  Lisp result;
  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  if (lisp_is_pair(lisp_cdr(args)) && lisp_type(lisp_car(lisp_cdr(args))) == LISP_INT)
    max = (long)lisp_int(lisp_car(lisp_cdr(args)));
  if (max < 0)
    max = 0;
  f = fopen(lisp_string(lisp_car(args)), "rb");
  if (!f)
    return lisp_false();
  text = galloc((size_t)max + 1);
  if (!text) {
    fclose(f);
    return lisp_false();
  }
  n = fread(text, 1, (size_t)max, f);
  fclose(f);
  text[n] = '\0';
  result = lisp_make_string2(text, ctx);
  gfree(text);
  return result;
}

/**
 * @brief Lisp function: where a program is installed
 * @details (find-program "name") — its full path, searched on PATH (on
 * Windows with its .exe/.cmd/... extensions, and the PATH in the registry
 * too), or #f when it isn't installed.
 * @return Lisp string, or #f
 */
Lisp l_findProgram(Lisp args, LispError *e, LispContext ctx) {
  char *found;
  Lisp result;
  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  if (!lisp_string(lisp_car(args))[0])
    return lisp_false();
  found = os_find_program(lisp_string(lisp_car(args)));
  if (!found)
    return lisp_false();
  result = lisp_make_string2(found, ctx);
  gfree(found);
  return result;
}

/**
 * @brief Lisp function: split a string on a separator
 * @details (string-split "text" "sep" [limit]) — the pieces between each
 * occurrence of `sep` (any length >= 1), empty ones included: "a,,b" on ","
 * is ("a" "" "b"). With `limit`, stops after that many pieces and drops the
 * rest — for command output that could be huge, since walking a long list
 * recursively in Lisp is bounded by the interpreter's stack.
 * @return Lisp list of strings
 */
Lisp l_stringSplit(Lisp args, LispError *e, LispContext ctx) {
  const char *text;
  const char *sep;
  size_t sep_len;
  long limit = -1;
  long count = 0;
  const char *start;
  const char *hit;
  char *piece;
  Lisp head;
  Lisp tail;
  Lisp cell;

  if (!lisp_is_pair(args) || !lisp_is_pair(lisp_cdr(args)) ||
      lisp_type(lisp_car(args)) != LISP_STRING ||
      lisp_type(lisp_car(lisp_cdr(args))) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  text = lisp_string(lisp_car(args));
  sep = lisp_string(lisp_car(lisp_cdr(args)));
  sep_len = strlen(sep);
  if (sep_len == 0) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  args = lisp_cdr(lisp_cdr(args));
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_INT)
    limit = (long)lisp_int(lisp_car(args));

  head = lisp_null();
  tail = lisp_null();
  start = text;
  while (limit < 0 || count < limit) {
    hit = strstr(start, sep);
    piece = hit ? utilStrndup(start, (size_t)(hit - start)) : utilStrdup(start);
    if (!piece)
      break;
    cell = lisp_cons(lisp_make_string2(piece, ctx), lisp_null(), ctx);
    gfree(piece);
    if (lisp_is_null(head))
      head = cell;
    else
      lisp_set_cdr(tail, cell);
    tail = cell;
    count++;
    if (!hit)
      break;
    start = hit + sep_len;
  }
  return head;
}

#ifdef APP_DEBUG

/**
 * @brief Lisp function to open the memory inspector
 * @details (memory-inspector) — shows a "*memory*" buffer listing every
 * block currently tracked by gutils (galloc/grealloc), for spotting leaks
 * while the editor runs. Debug builds only. See memory_inspector.c.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp l_memoryInspectorOpen(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  memoryInspectorOpen();
  return lisp_null();
}

/**
 * @brief Lisp function to refresh the memory inspector in place
 * @details (memory-inspector-refresh) — bound to "r" under the "memory"
 * prefix, so the snapshot can be updated without losing scroll position.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp l_memoryInspectorRefresh(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  memoryInspectorRefresh();
  return lisp_null();
}

/**
 * @brief Lisp function to cycle the memory inspector's sort order
 * @details (memory-inspector-sort) — bound to "s" under the "memory"
 * prefix. Cycles recency -> size (largest first) -> file:line/func
 * location -> back to recency, re-rendering after each change.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp l_memoryInspectorCycleSort(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  memoryInspectorCycleSort();
  return lisp_null();
}

/**
 * @brief Lisp function to export the memory inspector's snapshot
 * @details (memory-inspector-export) — bound to "w" under the "memory"
 * prefix. Prompts for a file path (ESC cancels) and writes the currently
 * sorted snapshot to it as plain text.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp l_memoryInspectorExport(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  memoryInspectorExport();
  return lisp_null();
}

/**
 * @brief Lisp function: (memory-inspector-view)
 * @details Bound to "v" under the "memory" prefix. Switches between one row per allocation site (file:line, the default) and one row per block. See memory_inspector.c.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp l_memoryInspectorToggleView(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  memoryInspectorToggleView();
  return lisp_null();
}

/**
 * @brief Lisp function: (memory-inspector-baseline)
 * @details Bound to "b" under the "memory" prefix. Marks a baseline: from then on the sites view shows only what changed since, and the blocks view only the blocks allocated since and still alive. See memory_inspector.c.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp l_memoryInspectorMarkBaseline(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  memoryInspectorMarkBaseline();
  return lisp_null();
}

/**
 * @brief Lisp function: (memory-inspector-clear-baseline)
 * @details Bound to "B" under the "memory" prefix. Drops the baseline: back to everything tracked. See memory_inspector.c.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp l_memoryInspectorClearBaseline(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  memoryInspectorClearBaseline();
  return lisp_null();
}

/**
 * @brief Lisp function: (memory-inspector-goto)
 * @details Bound to ENTER under the "memory" prefix. Opens the line that allocated the block or site under the cursor, in the other pane when split. See memory_inspector.c.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp l_memoryInspectorGoto(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  memoryInspectorGoto();
  return lisp_null();
}

#endif

/**
 * @brief Lisp function: (write-file "path" "text") — writes text to path
 * as is (binary: no newline translation on Windows), replacing it.
 * @return #t, or #f if the file couldn't be written
 */
Lisp l_writeFile(Lisp args, LispError *e, LispContext ctx) {
  const char *path = lisp_string(lisp_car(args));
  const char *text = lisp_string(lisp_car(lisp_cdr(args)));
  size_t len = strlen(text);
  FILE *f;
  int ok;
  (void)e;
  (void)ctx;
  f = fopen(path, "wb");
  if (!f)
    return lisp_false();
  ok = fwrite(text, 1, len, f) == len;
  ok = (fclose(f) == 0) && ok;
  return lisp_make_bool(ok);
}

/**
 * @brief Defines this file's builtins in the Lisp environment.
 * @details Called by initBuiltins() (init.c); the name each builtin has in Lisp is the first argument.
 */
void builtinsSystemRegisterBuiltins(void) {
  registerBuiltin("editor-pwd", editorPwd);
  registerBuiltin("list-directory", listDirectory);
  registerBuiltin("write-file", l_writeFile);
  registerBuiltin("app-debug?", l_appDebugP);
  registerBuiltin("debug-log", l_debugLog);
  registerBuiltin("debug-log-level", l_debugLogLevel);
  registerBuiltin("debug-log-clear", l_debugLogClear);
  registerBuiltin("log-message", l_logMessage);
  registerBuiltin("expand-path", l_expandPath);
  registerBuiltin("file-attributes", l_fileAttributes);
  registerBuiltin("process-run", l_processRun);
  registerBuiltin("system-type", l_systemType);
  registerBuiltin("shell-quote", l_shellQuote);
  registerBuiltin("shell-run", l_shellRun);
  // File operations (dired's D, R, C, +): native, not rm/mv/cp/mkdir.
  registerBuiltin("delete-path", l_deletePath);
  registerBuiltin("move-paths", l_movePaths);
  registerBuiltin("copy-paths", l_copyPaths);
  registerBuiltin("make-directories", l_makeDirectories);
  registerBuiltin("process-start", l_processStart);
  registerBuiltin("read-file", l_readFile);
  registerBuiltin("find-program", l_findProgram);
  registerBuiltin("string-split", l_stringSplit);
#ifdef APP_DEBUG
  registerBuiltin("memory-inspector", l_memoryInspectorOpen);
  registerBuiltin("memory-inspector-refresh", l_memoryInspectorRefresh);
  registerBuiltin("memory-inspector-sort", l_memoryInspectorCycleSort);
  registerBuiltin("memory-inspector-export", l_memoryInspectorExport);
  registerBuiltin("memory-inspector-view", l_memoryInspectorToggleView);
  registerBuiltin("memory-inspector-baseline", l_memoryInspectorMarkBaseline);
  registerBuiltin("memory-inspector-clear-baseline", l_memoryInspectorClearBaseline);
  registerBuiltin("memory-inspector-goto", l_memoryInspectorGoto);
#endif
}
