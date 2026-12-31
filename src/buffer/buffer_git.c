/**
 * @file buffer_git.c
 * @brief Git information shown with a buffer
 * @details The branch name for the status bar and the per-line added / modified / deleted marks of the gutter,
 * refreshed when a buffer is opened and after a save, not on every frame.
 */

#include "buffer/buffer.h"
#include "buffer/buffer_internal.h"
#include "base/galloc.h"
#include "base/project_files.h"
#include "base/subprocess.h"
#include "base/utf8.h"

#include <string.h>

/***********************************************************************************************************************
 *
 *                                                 git integration
 *
 **********************************************************************************************************************/

/**
 * @brief Runs `git -C dir <args...>` (NULL-terminated) and returns its
 * stdout (stderr dropped), or NULL.
 * @details A 1s deadline: this runs synchronously inside bufferCreate() on
 * every file open, so it must never be the reason a file takes a visible
 * moment to appear. No output cap: git's output here is a branch name or
 * one file's diff. Arguments as argv, so paths need no quoting.
 *
 * It runs by itself on opening a file, so the repository must not get to
 * choose a program for it to start: core.fsmonitor in .git/config names one.
 */
static char *gitRun(const char *dir, ...) {
  const long GIT_COMMAND_TIMEOUT_MS = 1000;
  char *argv[16];
  const char *arg;
  int n = 0;
  va_list ap;

  argv[n++] = "git";
  argv[n++] = "-C";
  argv[n++] = (char *)dir;
  argv[n++] = "-c";
  argv[n++] = "core.fsmonitor=false";
  va_start(ap, dir);
  while (n < 15 && (arg = va_arg(ap, const char *)) != NULL)
    argv[n++] = (char *)arg;
  va_end(ap);
  argv[n] = NULL;
  return runArgvCaptureQuiet(argv, GIT_COMMAND_TIMEOUT_MS, 0, NULL);
}

/**
 * @brief Parses a unified-diff hunk header ("@@ -old_start[,old_lines]
 * +new_start[,new_lines] @@"). old_lines/new_lines default to 1 when git
 * omits them (a single-line hunk).
 * @return 1 on success, 0 if `line` isn't a hunk header.
 */
static int gitParseHunkHeader(const char *line, int *old_start, int *old_lines,
                              int *new_start, int *new_lines) {
  const char *minus = strchr(line, '-');
  const char *plus = strchr(line, '+');
  if (!minus || !plus)
    return 0;
  *old_lines = 1;
  *new_lines = 1;
  if (sscanf(minus, "-%d,%d", old_start, old_lines) < 1)
    return 0;
  if (sscanf(plus, "+%d,%d", new_start, new_lines) < 1)
    return 0;
  return 1;
}

/**
 * @brief Refreshes buf->git_branch/git_dirty/git_lines[] by shelling out to
 * git. Deliberately NOT called on every frame — editorRefreshScreen() runs
 * every ~50ms tick, and re-running three git subprocesses that often would
 * be far too slow. Called instead on buffer-open and after-save, which is
 * when the answer can actually have changed.
 */
void bufferRefreshGitInfo(struct buffer_t *buf) {
  char *dir_str;
  char *file_str;
  char *branch;
  char *status;
  char *diff;
  char *line;
  int old_start;
  int old_lines;
  int new_start;
  int new_lines;
  GitLineStatus status2;
  int i;
  int idx;
  gfree(buf->git_lines);
  buf->git_lines = NULL;
  buf->git_lines_count = 0;
  buf->git_available = 0;
  buf->git_dirty = 0;
  buf->git_branch[0] = '\0';

  if (buf->type != FILE_BUFF || !buf->path || !buf->fullname)
    return;

  dir_str = (char *)utf8ToString(buf->path);
  file_str = (char *)utf8ToString(buf->fullname);

  branch = gitRun(dir_str, "rev-parse", "--abbrev-ref", "HEAD", (char *)NULL);
  if (!branch) {
    gfree(dir_str);
    gfree(file_str);
    return; // not a git repo (or git isn't installed) — leave everything c
            // eared
  }
  strncpy(buf->git_branch, branch, sizeof(buf->git_branch) - 1);
  buf->git_branch[sizeof(buf->git_branch) - 1] = '\0';
  buf->git_available = 1;
  gfree(branch);

  status =
      gitRun(dir_str, "status", "--porcelain", "--", file_str, (char *)NULL);
  buf->git_dirty = status != NULL;
  gfree(status);

  if (buf->numrows > 0) {
    buf->git_lines = gcalloc(buf->numrows, sizeof(GitLineStatus));
    buf->git_lines_count = buf->git_lines ? buf->numrows : 0;
  }

  diff = gitRun(dir_str, "diff", "--no-color", "--no-ext-diff",
                "--no-textconv", "-U0", "--", file_str, (char *)NULL);
  if (diff && buf->git_lines) {
    line = strtok(diff, "\n");
    while (line) {
      if (line[0] == '@' && line[1] == '@') {
        if (gitParseHunkHeader(line, &old_start, &old_lines, &new_start,
                               &new_lines)) {
          if (new_lines > 0) {
            status2 = (old_lines == 0) ? GIT_LINE_ADDED : GIT_LINE_MODIFIED;
            for (i = 0; i < new_lines; i++) {
              idx = new_start - 1 + i; // 0-based
              if (idx >= 0 && idx < buf->git_lines_count)
                buf->git_lines[idx] = status2;
            }
          } else {
            // Pure deletion: no line of its own to mark. "-U0" puts
            // new_start on the line before the gap (0 when the deleted
            // lines were the first ones), so mark that line's bottom
            // edge, or the first line's top edge. A line already marked
            // as changed keeps that mark.
            idx = new_start > 0 ? new_start - 1 : 0;
            if (idx >= 0 && idx < buf->git_lines_count &&
                buf->git_lines[idx] == GIT_LINE_NONE)
              buf->git_lines[idx] =
                  new_start > 0 ? GIT_LINE_DELETED_BELOW : GIT_LINE_DELETED_ABOVE;
          }
        }
      }
      line = strtok(NULL, "\n");
    }
  }
  gfree(diff);
  gfree(dir_str);
  gfree(file_str);
}
