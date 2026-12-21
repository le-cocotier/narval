/**
 * @file daemon.h
 * @brief Daemon mode: one narval process serving several terminal windows.
 * @details `narval --daemon` keeps the buffers, the Lisp interpreter, the
 * language servers and the terminal panes; `narval -c [file]`, run in any
 * terminal, opens a window on it. Each window has its own layout, popups
 * and status line; the text is shared. See daemon.c.
 */
#ifndef DAEMON_H_
#define DAEMON_H_

#include "lisp/lisp.h"

// The daemon name used when none is given (--daemon=NAME, --name=NAME).
#define DAEMON_DEFAULT_NAME "server"

/**
 * @brief Runs the daemon until it is stopped, in the foreground
 * (--foreground; clientStartDaemon() runs it that way in the background). The editor is initialised
 * here; the caller tears it down (deInitEditor(), bFree_structs()) after a
 * return of 0.
 * @return 0, or 1 if it couldn't start (already running, no socket).
 */
int daemonMain(const char *name);

// 1 inside a running daemon: CTRL-x CTRL-c then closes the window it was
// typed in, not the editor.
int daemonIsRunning(void);

// 1 when the current window is a `narval -w` one and a file a program is
// waiting for has unsaved changes: quitting it then asks first, since the
// changes go with the window.
int daemonWindowWaitUnsaved(void);

// The Lisp values in the windows' saved views (their list popups), for
// the collector (lisp_gc.c).
void daemonVisitLispRoots(LispRootVisitor visit, LispContext ctx);

/**
 * @brief Starts the daemon called `name` in the background (detached from
 * the terminal, its output in <narval dir>/daemon-NAME.log) and waits
 * until it takes connections. `narval --daemon` without --foreground, and
 * `narval -c` when none is running.
 * @return 0, or 1 with the reason on stderr.
 */
int clientStartDaemon(const char *name);

/**
 * @brief Runs a client window (narval -c) on the daemon called `name`,
 * opening `files` (relative to the current directory) in it. A "+N"
 * before a file puts its cursor on line N.
 * @param wait narval -w: the window is for a program that waits on this
 * process ($EDITOR). The daemon closes the window's files with it, and the
 * exit code says how it ended: 0 when it was quit, 1 when it was given up
 * on (M-x editor-abort) or the daemon stopped meanwhile.
 * @return The process exit code.
 */
int clientMain(const char *name, char *const *files, int n_files, int wait);

// 1 when a daemon called `name` is running, without starting one.
int clientDaemonRunning(const char *name);

/**
 * @brief narval --kill: stops the daemon called `name`. It refuses while a
 * buffer has unsaved changes, unless `force`.
 * @return The process exit code.
 */
int clientKill(const char *name, int force);

#endif // DAEMON_H_
