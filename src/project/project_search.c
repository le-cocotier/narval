/**
 * @file project_search.c
 * @brief Project-wide search: grep the tree, list the hits in a buffer,
 * jump from a hit to the file and line it came from.
 * @details The search itself shells out rather than walking the tree in C.
 * `git grep` already knows which files are worth searching (tracked ones,
 * so .gitignore is honored for free) and skips binaries; plain `grep -r`
 * covers the non-repo case. Reimplementing either — directory recursion,
 * binary sniffing, ignore rules — would be a lot of code to arrive back at
 * what's already installed on both platforms the editor targets.
 *
 * Results live in an ordinary read-only scratch buffer, so scrolling,
 * splitting and buffer switching all work on it without special cases.
 * The one piece of special behavior is the buffer's focus_prefix: landing
 * in this buffer activates the "search" prefix, which is where ENTER is
 * bound to "jump to the result under the cursor".
 */

#include "project/project_search.h"
#include "base/define.h"
#include "base/galloc.h"

#include "buffer/buffer.h"
#include "buffer/syntax_highlighter.h"
#include "builtins/builtins.h"
#include "core/data.h"
#include "core/editor_op.h"
#include "core/input.h"
#include "project/project.h"
#include "base/project_files.h"
#include "ui/split_screen.h"
#include "base/subprocess.h"
#include "base/utf8.h"
#include "base/utils.h"
#include "os/os.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern EditorConfig E;

#define SEARCH_BUFFER_NAME "*search*"
#define SEARCH_PREFIX_NAME "search"

// A search that matches half the tree is a mistake, not a query — these
// caps keep one from turning into a multi-second freeze or a buffer with
// more rows than the file it came from.
#define SEARCH_MAX_HITS 5000
#define SEARCH_MAX_OUTPUT (8 * 1024 * 1024)
#define SEARCH_TIMEOUT_MS 5000
#define SEARCH_MAX_TEXT 300
#define SEARCH_MAX_PATTERN 256

typedef struct {
  char *abs_path; // absolute, for opening the file
  char *rel_path; // relative to the search root, for display
  int line;       // 1-based, as grep reports it
  int col;        // 0-based character to land on (0 for grep hits)
  char *text;     // the matching line, tabs expanded and trimmed
} SearchHit;

static SearchHit *s_hits = NULL;
static int s_hit_count = 0;

// results-buffer row -> index into s_hits, or -1 for a row that isn't a
// result (the header, a blank spacer, a file-group heading). Built while
// rendering rather than derived from a fixed header height, so the layout
// can change without the jump target quietly drifting with it.
static int *s_row_hit = NULL;
static int s_row_count = 0;

static int s_results_buffer_id = -1;
static char s_root[PATH_MAX] = "";
static int s_truncated = 0;
// The results buffer's first line. Grep results describe their own query;
// other lists (LSP references, diagnostics) bring theirs.
static char s_title[SEARCH_MAX_PATTERN + 128] = "";

// ─── Result storage ─────────────────────────────────────────────────────────

static void clearHits(void) {
  int i;
  for (i = 0; i < s_hit_count; i++) {
    gfree(s_hits[i].abs_path);
    gfree(s_hits[i].rel_path);
    gfree(s_hits[i].text);
  }
  gfree(s_hits);
  s_hits = NULL;
  s_hit_count = 0;

  gfree(s_row_hit);
  s_row_hit = NULL;
  s_row_count = 0;
}

static void jobCancel(void);

void projectSearchFree(void) {
  jobCancel();
  clearHits();
}

// ─── Building the command ───────────────────────────────────────────────────

// What a search looks for beyond the literal text.
#define SEARCH_UNTRACKED 1 // files git doesn't track yet (not the ignored ones)
#define SEARCH_WORD 2      // whole words only
#define SEARCH_SMART_CASE 4 // no capital in the pattern: any case matches

/**
 * @brief SEARCH_SMART_CASE: a pattern without a capital letter ignores case, one
 * with a capital matches it exactly. Typing "parsearg" finds ParseArg.
 */
static int searchIgnoresCase(const char *pattern, const int flags) {
  if (!(flags & SEARCH_SMART_CASE))
    return 0;
  for (; *pattern; pattern++)
    if (*pattern >= 'A' && *pattern <= 'Z')
      return 0;
  return 1;
}

static int foldByte(const int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int isWordByte(const unsigned char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         c == '_' || c >= 0x80;
}

/**
 * @brief Does `line` contain `pattern` literally, as the search flags say?
 */
static int lineMatches(const char *line, const size_t line_len, const char *pattern,
                       const size_t pattern_len, const int flags, const int fold) {
  size_t i;
  size_t k;
  if (pattern_len == 0 || line_len < pattern_len)
    return 0;
  for (i = 0; i + pattern_len <= line_len; i++) {
    for (k = 0; k < pattern_len; k++) {
      const int a = (unsigned char)line[i + k];
      const int b = (unsigned char)pattern[k];
      if (fold ? foldByte(a) != foldByte(b) : a != b)
        break;
    }
    if (k < pattern_len)
      continue;
    if ((flags & SEARCH_WORD) &&
        ((i > 0 && isWordByte((unsigned char)line[i - 1])) ||
         (i + pattern_len < line_len && isWordByte((unsigned char)line[i + pattern_len]))))
      continue;
    return 1;
  }
  return 0;
}

// ─── Searching without git ──────────────────────────────────────────────────

typedef struct {
  const char *pattern;
  size_t pattern_len;
  int flags;
  int fold;
  long long deadline;
  char *out; // "path:line:text\n"..., galloc'd
  size_t len;
  size_t cap;
  int hits;
  int max_hits; // 0: no limit but the output size
  int stop;     // cap or deadline reached
} PlainSearch;

static void plainSearchAppend(PlainSearch *ps, const char *rel,
                              const int line_no, const char *text,
                              const size_t text_len) {
  char prefix[OS_PATH_MAX + 32];
  const int prefix_len =
      snprintf(prefix, sizeof(prefix), "%s:%d:", rel, line_no);
  const size_t need = (size_t)prefix_len + text_len + 2;
  char *grown;
  size_t cap;

  if (ps->len + need > SEARCH_MAX_OUTPUT) {
    ps->stop = 1;
    return;
  }
  if (ps->len + need > ps->cap) {
    cap = ps->cap ? ps->cap : 4096;
    while (ps->len + need > cap)
      cap *= 2;
    grown = grealloc(ps->out, cap);
    if (!grown) {
      ps->stop = 1;
      return;
    }
    ps->out = grown;
    ps->cap = cap;
  }
  memcpy(ps->out + ps->len, prefix, (size_t)prefix_len);
  ps->len += (size_t)prefix_len;
  memcpy(ps->out + ps->len, text, text_len);
  ps->len += text_len;
  ps->out[ps->len++] = '\n';
  ps->out[ps->len] = '\0';
  // One more than is shown: parseResults() then knows there were more.
  if (++ps->hits > ps->max_hits && ps->max_hits > 0)
    ps->stop = 1;
}

/**
 * @brief Searches one file: every line containing the pattern, literally.
 * Files with a NUL byte in their first 8 KiB are binary and skipped, as
 * grep -I and git grep -I do.
 */
static int plainSearchFile(const char *rel, const char *full, void *ctx) {
  PlainSearch *ps = ctx;
  FILE *f;
  char *data;
  long size;
  size_t got;
  const char *line;
  const char *end;
  const char *stop;
  size_t line_len;
  int line_no = 0;

  if (os_monotonic_ms() > ps->deadline) {
    ps->stop = 1;
    return 1;
  }
  f = fopen(full, "rb");
  if (!f)
    return 0;
  if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0 ||
      size > 64L * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return 0;
  }
  data = galloc((size_t)size);
  got = data ? fread(data, 1, (size_t)size, f) : 0;
  fclose(f);
  if (!data || memchr(data, '\0', got < 8192 ? got : 8192)) {
    gfree(data);
    return 0;
  }

  stop = data + got;
  for (line = data; line < stop && !ps->stop; line = end + 1) {
    end = memchr(line, '\n', (size_t)(stop - line));
    if (!end)
      end = stop;
    line_no++;
    line_len = (size_t)(end - line);
    if (line_len > 0 && line[line_len - 1] == '\r')
      line_len--;
    if (lineMatches(line, line_len, ps->pattern, ps->pattern_len, ps->flags, ps->fold))
      plainSearchAppend(ps, rel, line_no, line, line_len);
  }
  gfree(data);
  return ps->stop;
}

/**
 * @brief The git grep command line for `pattern`, NULL-terminated, in `argv`
 * (room for 16).
 */
static void gitGrepArgv(char **argv, const char *pattern, const char *root, const int flags) {
  int n = 0;
  argv[n++] = "git";
  argv[n++] = "-C";
  argv[n++] = (char *)root;
  argv[n++] = "-c"; // not the repository's core.fsmonitor program
  argv[n++] = "core.fsmonitor=false";
  argv[n++] = "grep";
  argv[n++] = "-I";
  argv[n++] = "-n";
  argv[n++] = "--no-color";
  argv[n++] = "-F";
  if (flags & SEARCH_UNTRACKED)
    argv[n++] = "--untracked";
  if (searchIgnoresCase(pattern, flags))
    argv[n++] = "-i";
  if (flags & SEARCH_WORD)
    argv[n++] = "-w";
  argv[n++] = "-e";
  argv[n++] = (char *)pattern;
  argv[n] = NULL;
}

/**
 * @brief Runs the search and returns raw "path:line:text" output, paths
 * relative to `root`; *truncated is set when a limit (time, output size)
 * cut it short, so the results are not all there is.
 * @details The pattern is literal: someone typing "a[0]" into a search
 * prompt means those four characters, not a regex character class. In a
 * git repository, git grep: tracked files, the untracked ones with
 * SEARCH_UNTRACKED, .gitignore honored, binaries skipped (-I). Elsewhere,
 * the same search done here, over every file the project walker visits.
 */
static char *runSearchEx(const char *pattern, const char *root, const int flags,
                         int *truncated) {
  char *argv[16];
  PlainSearch ps;
  int status = 0;
  char *out;

  *truncated = 0;
  if (projectIsGitRepo(root)) {
    gitGrepArgv(argv, pattern, root, flags);
    out = runArgvCaptureQuiet(argv, SEARCH_TIMEOUT_MS, SEARCH_MAX_OUTPUT, &status);
    *truncated = status == -1; // killed: time or size
    return out;
  }

  memset(&ps, 0, sizeof(ps));
  ps.pattern = pattern;
  ps.pattern_len = strlen(pattern);
  ps.flags = flags;
  ps.fold = searchIgnoresCase(pattern, flags);
  ps.deadline = os_monotonic_ms() + SEARCH_TIMEOUT_MS;
  if (ps.pattern_len == 0)
    return NULL;
  projectWalkFiles(root, plainSearchFile, &ps);
  *truncated = ps.stop;
  return ps.out;
}

// ─── Parsing ────────────────────────────────────────────────────────────────

/**
 * @brief Splits one grep output line into path, line number and text.
 * @details Scans for the first ":<digits>:" rather than just the first two
 * colons, so a path that itself contains a colon doesn't shift everything
 * one field to the left.
 * @return 1 on success (with *out_* filled, pointing into `line`), 0 if
 * the line isn't in grep's format at all.
 */
static int parseGrepLine(char *line, char **out_path, int *out_line,
                         char **out_text) {
  char *colon;
  char *p;
  int number;
  for (colon = strchr(line, ':'); colon; colon = strchr(colon + 1, ':')) {
    p = colon + 1;
    if (!isdigit((unsigned char)*p))
      continue;

    number = 0;
    while (isdigit((unsigned char)*p)) {
      number = number * 10 + (*p - '0');
      p++;
    }
    if (*p != ':')
      continue; // digits, but not a "path:line:" field

    *colon = '\0';
    *out_path = line;
    *out_line = number;
    *out_text = p + 1;
    return 1;
  }
  return 0;
}

/**
 * @brief Copies `src` into a fresh string with tabs expanded to a single
 * space, leading whitespace dropped and the whole thing capped at
 * SEARCH_MAX_TEXT characters.
 * @details A matching line is shown for recognition, not for editing —
 * its own indentation would just push the interesting part off the right
 * edge, and a minified or generated file could otherwise contribute a
 * single row thousands of columns wide.
 */
static char *cleanText(const char *src) {
  char *out;
  size_t n;
  unsigned char c;
  while (*src == ' ' || *src == '\t')
    src++;

  out = galloc(SEARCH_MAX_TEXT + 1);
  if (!out)
    return NULL;

  n = 0;
  for (; *src && n < SEARCH_MAX_TEXT; src++) {
    c = (unsigned char)*src;
    if (c == '\t')
      out[n++] = ' ';
    else if (c < 0x20)
      ; // stray control bytes would corrupt the row — skip it
    else
      out[n++] = (char)c;
  }
  out[n] = '\0';
  return out;
}

static int parseResults(char *output, const char *root) {
  const size_t root_len = strlen(root);

  char *saveptr = NULL;
  char *line;
  char *path;
  char *text;
  int line_no;
  char abs[PATH_MAX];
  const char *rel;
  SearchHit *grown;
  SearchHit *hit;
  for (line = utilStrtok(output, "\n", &saveptr); line;
       line = utilStrtok(NULL, "\n", &saveptr)) {
    if (s_hit_count >= SEARCH_MAX_HITS) {
      s_truncated = 1;
      break;
    }

    path = NULL;
    text = NULL;
    line_no = 0;
    if (!parseGrepLine(line, &path, &line_no, &text))
      continue;

    // git grep reports paths relative to the repo root, plain grep
    // relative to (or under) whatever root it was handed. Store both
    // forms: absolute is what opens the file, relative is what reads
    // well in a narrow pane.
    if (os_path_is_absolute(path))
      snprintf(abs, sizeof(abs), "%s", path);
    else
      snprintf(abs, sizeof(abs), "%s/%s", root, path);

    rel = abs;
    if (strncmp(abs, root, root_len) == 0 && abs[root_len] == '/')
      rel = abs + root_len + 1;

    grown = grealloc(s_hits, (size_t)(s_hit_count + 1) * sizeof(SearchHit));
    if (!grown)
      break;
    s_hits = grown;

    hit = &s_hits[s_hit_count];
    hit->abs_path = utilStrdup(abs);
    hit->rel_path = utilStrdup(rel);
    hit->line = line_no;
    hit->col = 0;
    hit->text = cleanText(text);

    if (!hit->abs_path || !hit->rel_path || !hit->text) {
      gfree(hit->abs_path);
      gfree(hit->rel_path);
      gfree(hit->text);
      break;
    }
    s_hit_count++;
  }

  return s_hit_count;
}

// ─── Rendering ──────────────────────────────────────────────────────────────

/**
 * @brief Appends one line to the results buffer, recording which hit (if
 * any) that row jumps to.
 */
static void addRow(Buffer *buf, const char *text, const int hit_index) {
  int *grown = grealloc(s_row_hit, (size_t)(s_row_count + 1) * sizeof(int));
  Utf8Char *u;
  if (!grown)
    return;
  s_row_hit = grown;
  s_row_hit[s_row_count++] = hit_index;

  u = stringToUtf8((unsigned char *)text);
  if (!u)
    return;
  bufferInsertRow(buf, buf->numrows, u, utf8StringLen(u) - 1);
  gfree(u);
}

static void clearBufferRows(Buffer *buf) {
  int i;
  for (i = 0; i < buf->numrows; i++) {
    gfree(buf->row[i].characters);
    gfree(buf->row[i].attrs);
  }
  gfree(buf->row);
  buf->row = NULL;
  buf->numrows = 0;
  buf->x = 0;
  buf->y = 0;
}

/**
 * @brief Number of distinct files among the hits (consecutive grouping, as
 * displayed).
 */
static int countFiles(void) {
  int files = 0;
  int i;
  for (i = 0; i < s_hit_count; i++)
    if (i == 0 || strcmp(s_hits[i].rel_path, s_hits[i - 1].rel_path) != 0)
      files++;
  return files;
}

/**
 * @brief Fills the results buffer, grouping consecutive hits under the
 * file they came from.
 * @details Grep repeats the path on every line; a file heading plus bare
 * line numbers says the same thing in far less width, which matters as
 * soon as the results share the screen with the file you're jumping into.
 */
static void renderResults(Buffer *buf) {
  int i;
  char row[SEARCH_MAX_TEXT + 32];
  int r;
  clearBufferRows(buf);
  gfree(s_row_hit);
  s_row_hit = NULL;
  s_row_count = 0;

  addRow(buf, s_title, -1);
  addRow(buf, "", -1);

  for (i = 0; i < s_hit_count; i++) {
    if (i == 0 || strcmp(s_hits[i].rel_path, s_hits[i - 1].rel_path) != 0) {
      if (i > 0)
        addRow(buf, "", -1);
      addRow(buf, s_hits[i].rel_path, -1);
    }

    snprintf(row, sizeof(row), "  %5d  %s", s_hits[i].line, s_hits[i].text);
    addRow(buf, row, i);
  }

  buf->dirty = 0;

  // Land on the first actual result rather than the header, so ENTER
  // does something useful the moment the buffer appears.
  for (r = 0; r < s_row_count; r++) {
    if (s_row_hit[r] >= 0) {
      buf->y = r;
      break;
    }
  }
}

// ─── Public entry points ────────────────────────────────────────────────────

static Buffer *openResultsBuffer(void) {
  Buffer *buf = bufferFindById(s_results_buffer_id);
  Utf8Char *name;
  if (!buf || buf->type != EXPLORER_BUFF) {
    name = stringToUtf8((unsigned char *)SEARCH_BUFFER_NAME);
    if (!name)
      return NULL;
    s_results_buffer_id = bufferCreate(name, READ_ONLY, EXPLORER_BUFF);
    gfree(name);
    buf = bufferFindById(s_results_buffer_id);
    if (!buf)
      return NULL;
    snprintf(buf->focus_prefix, sizeof(buf->focus_prefix), "%s",
             SEARCH_PREFIX_NAME);
  }
  return buf;
}

/** @brief `root` (NULL or "": the current project) made absolute, with no trailing slash. */
static int resolveRoot(const char *root, char *resolved, const size_t size) {
  char *cwd;
  size_t rlen;
  if (root && *root)
    snprintf(resolved, size, "%s", root);
  else {
    cwd = projectRootOrCwd();
    if (!cwd)
      return 0;
    snprintf(resolved, size, "%s", cwd);
    gfree(cwd);
  }
  // So the "is this path under the root" prefix test in parseResults() (and
  // the rel_path it produces) doesn't double up on a slash.
  rlen = strlen(resolved);
  while (rlen > 1 && resolved[rlen - 1] == '/')
    resolved[--rlen] = '\0';
  return 1;
}

/**
 * @brief Parses and shows what a search found.
 * @details `truncated`: a limit cut the search short — the results are
 * shown, and said to be incomplete rather than passed off as all of them.
 * `take_pane`: put them in the active pane; else only *search* is filled.
 * @return the number of matches.
 */
static int showSearchResults(const char *pattern, const char *resolved, char *output,
                             const int truncated, const int flags, const int take_pane) {
  Buffer *buf;
  EditorPane *active;
  struct prefix_t prefix;
  const char *what = (flags & SEARCH_WORD) ? "whole word " : "";

  snprintf(s_root, sizeof(s_root), "%s", resolved);
  clearHits();
  s_truncated = truncated;
  if (output)
    parseResults(output, resolved);
  gfree(output);

  if (s_hit_count == 0) {
    if (truncated)
      editorSetStatusMessage("Search for \"%s\" stopped at its time/size limit: no matches yet",
                             pattern);
    else
      editorSetStatusMessage("No matches for \"%s\"", pattern);
    return 0;
  }

  buf = openResultsBuffer();
  if (!buf)
    return -1;
  snprintf(s_title, sizeof(s_title), "%d match%s for %s\"%s\" in %d file%s%s",
           s_hit_count, s_hit_count == 1 ? "" : "es", what, pattern, countFiles(),
           countFiles() == 1 ? "" : "s", s_truncated ? " (truncated)" : "");
  renderResults(buf);

  if (!take_pane) {
    editorSetStatusMessage("%d match%s for \"%s\"%s: see the *search* buffer", s_hit_count,
                           s_hit_count == 1 ? "" : "es", pattern,
                           s_truncated ? " (truncated)" : "");
    return s_hit_count;
  }

  active = splitScreenGetActivePane();
  active->buffer_id = s_results_buffer_id;
  active->cursor_y = buf->y;
  active->cursor_x = 0;
  active->y_offset = 0;
  active->x_offset = 0;

  prefix = find_prefix(SEARCH_PREFIX_NAME);
  if (prefix.prefix_id != -1)
    E.prefix_state = prefix.prefix_id;

  if (s_truncated)
    editorSetStatusMessage("%d match%s for \"%s\" (truncated: the search hit its limit, "
                           "narrow it) — ENTER to jump",
                           s_hit_count, s_hit_count == 1 ? "" : "es", pattern);
  else
    editorSetStatusMessage("%d match%s for \"%s\" — ENTER to jump", s_hit_count,
                           s_hit_count == 1 ? "" : "es", pattern);
  return s_hit_count;
}

static int searchNow(const char *pattern, const char *root, const int flags) {
  char resolved[PATH_MAX];
  char *output;
  int truncated;
  if (!pattern || !*pattern)
    return -1;
  if (!resolveRoot(root, resolved, sizeof(resolved)))
    return -1;
  output = runSearchEx(pattern, resolved, flags, &truncated);
  return showSearchResults(pattern, resolved, output, truncated, flags, 1);
}

int projectSearchRun(const char *pattern, const char *root) {
  return searchNow(pattern, root, SEARCH_UNTRACKED | SEARCH_SMART_CASE);
}

// ─── Searching in the background ────────────────────────────────────────────
// The prompt's search must not freeze the editor on a large project: git
// grep runs as a child process whose output is read a slice per tick of the
// run loop (projectSearchTick()), or, outside a repository, the files are
// searched a slice per tick. The results appear when it ends.

typedef struct {
  OsProc *proc;      // git grep, or NULL:
  ProjectWalk *walk; // the files still to search here
  PlainSearch found; // the output so far, git's too
  int flags;
  char pattern[SEARCH_MAX_PATTERN + 1];
  char root[PATH_MAX];
  // What was in front of the user when it started (jobMayTakePane()).
  int pane;
  int buffer_id;
  int edit_seq;
} SearchJob;

static SearchJob *s_job = NULL;

#define SEARCH_JOB_TIMEOUT_MS 60000
// Spent per tick, so neither a flood of output nor a big tree holds the loop.
#define SEARCH_JOB_SLICE_MS 10

static void jobCancel(void) {
  if (!s_job)
    return;
  if (s_job->proc)
    os_proc_free(s_job->proc); // kills it if it is still running
  projectWalkClose(s_job->walk);
  gfree(s_job->found.out);
  gfree(s_job);
  s_job = NULL;
}

/**
 * @brief Is the user still where they asked for the search? Results that
 * come after they went on (typed, changed buffer or pane, opened a popup,
 * began a key chord) must not take the pane from under their hands.
 */
static int jobMayTakePane(const SearchJob *job) {
  const EditorPane *active = splitScreenGetActivePane();
  const Buffer *buf = bufferFindById(active->buffer_id);
  return E.layout.active_pane == job->pane && active->buffer_id == job->buffer_id && buf &&
         buf->edit_seq == job->edit_seq &&
         (E.prefix_state == 0 || E.prefix[E.prefix_state].sticky) &&
         !E.buffer_switcher.visible && !E.list_popup.visible && !E.file_finder.visible;
}

static void jobFinish(const int truncated) {
  SearchJob *job = s_job;
  char *output = job->found.out;
  size_t len = job->found.len;
  s_job = NULL;
  job->found.out = NULL;
  if (job->proc)
    os_proc_free(job->proc);
  projectWalkClose(job->walk);
  while (len > 0 && (output[len - 1] == '\n' || output[len - 1] == '\r'))
    output[--len] = '\0';
  showSearchResults(job->pattern, job->root, output, truncated, job->flags,
                    jobMayTakePane(job));
  gfree(job);
}

int projectSearchStart(const char *pattern, const char *root, const int whole_word) {
  char *argv[16];
  OsSpawn spawn;
  SearchJob *job;
  const EditorPane *active = splitScreenGetActivePane();
  const Buffer *buf = bufferFindById(active->buffer_id);
  if (!pattern || !*pattern)
    return -1;
  if (strlen(pattern) > SEARCH_MAX_PATTERN) {
    editorSetStatusMessage("Search text too long (%d bytes at most)", SEARCH_MAX_PATTERN);
    return -1;
  }
  jobCancel();
  job = gcalloc(1, sizeof(*job));
  if (!job)
    return -1;
  s_job = job;
  if (!resolveRoot(root, job->root, sizeof(job->root))) {
    jobCancel();
    return -1;
  }
  snprintf(job->pattern, sizeof(job->pattern), "%s", pattern);
  job->flags = SEARCH_UNTRACKED | (whole_word ? SEARCH_WORD : SEARCH_SMART_CASE);
  job->pane = E.layout.active_pane;
  job->buffer_id = active->buffer_id;
  job->edit_seq = buf ? buf->edit_seq : 0;
  job->found.pattern = job->pattern;
  job->found.pattern_len = strlen(job->pattern);
  job->found.flags = job->flags;
  job->found.fold = searchIgnoresCase(job->pattern, job->flags);
  job->found.max_hits = SEARCH_MAX_HITS;
  job->found.deadline = os_monotonic_ms() + SEARCH_JOB_TIMEOUT_MS;

  if (projectIsGitRepo(job->root)) {
    gitGrepArgv(argv, job->pattern, job->root, job->flags);
    memset(&spawn, 0, sizeof(spawn));
    spawn.argv = (const char *const *)argv;
    spawn.stderr_mode = OS_STDERR_DISCARD;
    spawn.no_prompt = 1;
    job->proc = os_proc_spawn(&spawn);
  }
  if (!job->proc)
    job->walk = projectWalkOpen(job->root);
  if (!job->proc && !job->walk) {
    jobCancel();
    return -1;
  }
  editorSetStatusMessage("Searching for \"%s\" ...", pattern);
  return 0;
}

int projectSearchBusy(void) { return s_job && s_job->walk; }

int projectSearchStreams(OsStream **streams, const int max) {
  if (!s_job || !s_job->proc || max < 1)
    return 0;
  streams[0] = os_proc_output(s_job->proc);
  return 1;
}

/** @brief Adds git's output to the job's; 0 once a limit is reached. */
static int jobAppend(PlainSearch *ps, const char *data, const size_t n) {
  char *grown;
  size_t cap;
  size_t i;
  if (ps->len + n + 1 > SEARCH_MAX_OUTPUT)
    return 0;
  if (ps->len + n + 1 > ps->cap) {
    cap = ps->cap ? ps->cap : 16384;
    while (ps->len + n + 1 > cap)
      cap *= 2;
    grown = grealloc(ps->out, cap);
    if (!grown)
      return 0;
    ps->out = grown;
    ps->cap = cap;
  }
  memcpy(ps->out + ps->len, data, n);
  ps->len += n;
  ps->out[ps->len] = '\0';
  for (i = 0; i < n; i++)
    ps->hits += data[i] == '\n';
  return ps->hits <= ps->max_hits; // more than can be shown: enough
}

void projectSearchTick(void) {
  const long long slice_end = os_monotonic_ms() + SEARCH_JOB_SLICE_MS;
  char chunk[16384];
  char rel[OS_PATH_MAX];
  char full[OS_PATH_MAX];
  long n;
  int found;
  if (!s_job)
    return;
  do {
    if (s_job->proc) {
      n = os_stream_read(os_proc_output(s_job->proc), chunk, sizeof(chunk), 0);
      if (n < 0) { // the end of the output
        jobFinish(0);
        return;
      }
      if (n == 0)
        break;
      if (!jobAppend(&s_job->found, chunk, (size_t)n)) {
        jobFinish(1);
        return;
      }
    } else {
      found = projectWalkNext(s_job->walk, rel, sizeof(rel));
      if (found < 0) {
        jobFinish(0);
        return;
      }
      if (found == 0)
        continue;
      snprintf(full, sizeof(full), "%s/%s", s_job->root, rel);
      if (plainSearchFile(rel, full, &s_job->found)) {
        jobFinish(1);
        return;
      }
    }
  } while (os_monotonic_ms() < slice_end);
  if (os_monotonic_ms() > s_job->found.deadline)
    jobFinish(1);
}

void projectSearchPrompt(void) {
  Utf8Char *input = editorPrompt("Search project: %u (ESC to cancel)", NULL, 0);
  char *pattern;
  if (!input)
    return;

  pattern = (char *)utf8ToString(input);
  gfree(input);
  if (!pattern)
    return;

  if (*pattern)
    projectSearchStart(pattern, NULL, 0);
  gfree(pattern);
}

void projectSearchWord(void) {
  EditorPane *active = splitScreenGetActivePane();
  Buffer *buf = bufferFindById(active->buffer_id);
  const Row *row;
  char word[SEARCH_MAX_PATTERN + 1];
  int start;
  int end;
  int i;
  int k;
  size_t n = 0;
  if (!buf || buf->type == TERMINAL_BUFF || buf->y < 0 || buf->y >= buf->numrows) {
    editorSetStatusMessage("No word to search for here");
    return;
  }
  row = &buf->row[buf->y];
  start = buf->x > row->size ? row->size : buf->x;
  end = start;
  // The word the cursor is in or at the end of ('#' belongs to is_word_char(), not to names).
  while (start > 0 && is_word_char(&row->characters[start - 1]) &&
         row->characters[start - 1].character[0] != '#')
    start--;
  while (end < row->size && is_word_char(&row->characters[end]) &&
         row->characters[end].character[0] != '#')
    end++;
  for (i = start; i < end; i++) {
    if (n + (size_t)row->characters[i].length >= sizeof(word))
      break;
    for (k = 0; k < row->characters[i].length; k++)
      word[n++] = (char)row->characters[i].character[k];
  }
  word[n] = '\0';
  if (n == 0) {
    editorSetStatusMessage("No word under the cursor");
    return;
  }
  projectSearchStart(word, NULL, 1);
}

/**
 * @brief Finds an already-open buffer for `abs_path`, so repeatedly
 * jumping into the same file doesn't stack up a new buffer every time.
 * @details Compares full paths: bufferFindByFilename() only knows
 * basenames, which would happily hand back the wrong init.lisp.
 */
static int findOpenBufferByPath(const char *abs_path) {
  int first;
  Buffer *b;
  char *full;
  int same;
  if (E.buffers == NULL)
    return -1;

  first = E.buffers->buffer_id;
  b = E.buffers;
  do {
    if (b->type == FILE_BUFF && b->fullname) {
      full = (char *)utf8ToString(b->fullname);
      if (full) {
        same = os_path_equal(full, abs_path);
        gfree(full);
        if (same)
          return b->buffer_id;
      }
    }
    b = b->next;
  } while (b->buffer_id != first);

  return -1;
}

void projectSearchGotoCursor(void) {
  EditorPane *active = splitScreenGetActivePane();
  Buffer *results = bufferFindById(active->buffer_id);
  int row;
  int index;
  int r;
  SearchHit *hit;
  int existing;
  Utf8Char *upath;
  int id;
  Buffer *target;
  int line;
  if (!results || results->buffer_id != s_results_buffer_id) {
    editorSetStatusMessage("Not in the search results buffer");
    return;
  }

  row = results->y;
  if (row < 0 || row >= s_row_count || s_row_hit == NULL)
    return;

  // The cursor can legitimately be sitting on a row that isn't itself a
  // result — the header, a blank spacer, a file heading. Rather than do
  // nothing (which just reads as ENTER being broken), take the nearest
  // result: forward first, so ENTER on a file heading opens that file's
  // first hit, then backward for the trailing rows below the last one.
  index = s_row_hit[row];
  if (index < 0) {
    for (r = row + 1; r < s_row_count && index < 0; r++)
      index = s_row_hit[r];
    for (r = row - 1; r >= 0 && index < 0; r--)
      index = s_row_hit[r];
  }
  if (index < 0 || index >= s_hit_count)
    return; // no results at all

  hit = &s_hits[index];

  // With the screen already split, open into the other pane so the
  // result list stays on screen — the same "list on one side, file on
  // the other" arrangement the explorer sidebar uses. Unsplit, there's
  // nowhere else to put it, so it replaces the results in place (they're
  // still one buffer switch away).
  //
  // splitScreenFocusOtherRealPane() rather than a plain pane-rotate: with
  // the explorer sidebar also open (results + sidebar + this pane, or
  // just results + sidebar), a blind "next pane" could land on the
  // sidebar itself and silently overwrite the tree with the opened file.
  if (splitScreenFocusOtherRealPane())
    active = splitScreenGetActivePane();

  existing = findOpenBufferByPath(hit->abs_path);
  if (existing != -1) {
    active->buffer_id = existing;
  } else {
    upath = stringToUtf8((unsigned char *)hit->abs_path);
    if (!upath)
      return;
    id = bufferCreate(upath, READ_AND_WRITE, FILE_BUFF);
    gfree(upath);
    if (id == -1) {
      editorSetStatusMessage("Could not open %s", hit->rel_path);
      return;
    }
    active->buffer_id = id;
  }

  target = bufferFindById(active->buffer_id);
  if (!target)
    return;

  line = hit->line - 1; // grep counts from 1, buffers from 0
  if (line < 0)
    line = 0;
  if (line >= target->numrows)
    line = target->numrows > 0 ? target->numrows - 1 : 0;
  target->y = line;
  target->x = hit->col;
  if (target->numrows > 0 && target->x > target->row[line].size)
    target->x = target->row[line].size;

  // Leave the scroll offset to editorScroll() on the next redraw, same
  // as editor-goto-line — it's the one place that knows the pane's
  // height and gutter width.
  E.prefix_state = 0;
  editorSetStatusMessage("%s:%d", hit->rel_path, hit->line);
}

// ─── Other location lists ───────────────────────────────────────────────────

/**
 * @brief Shows `n` locations in the results buffer, under `title`, with the
 * same grouping by file and ENTER-to-jump as a project search.
 * @details Paths are shown relative to the project root when they're
 * under it. Replaces whatever results were shown before.
 */
void projectSearchShowLocations(const char *title, const SearchLocation *locs,
                                const int n) {
  char *cwd;
  size_t cwd_len;
  const char *rel;
  SearchHit *grown;
  SearchHit *hit;
  Buffer *buf;
  EditorPane *active;
  struct prefix_t prefix;
  int i;

  clearHits();
  s_truncated = 0;
  cwd = projectRootOrCwd();
  cwd_len = cwd ? strlen(cwd) : 0;
  snprintf(s_root, sizeof(s_root), "%s", cwd ? cwd : "");

  for (i = 0; i < n && i < SEARCH_MAX_HITS; i++) {
    grown = grealloc(s_hits, (size_t)(s_hit_count + 1) * sizeof(SearchHit));
    if (!grown)
      break;
    s_hits = grown;
    rel = locs[i].abs_path;
    if (cwd && strncmp(rel, cwd, cwd_len) == 0 && rel[cwd_len] == '/')
      rel += cwd_len + 1;
    hit = &s_hits[s_hit_count];
    hit->abs_path = utilStrdup(locs[i].abs_path);
    hit->rel_path = utilStrdup(rel);
    hit->line = locs[i].line;
    hit->col = locs[i].col;
    hit->text = cleanText(locs[i].text ? locs[i].text : "");
    if (!hit->abs_path || !hit->rel_path || !hit->text) {
      gfree(hit->abs_path);
      gfree(hit->rel_path);
      gfree(hit->text);
      break;
    }
    s_hit_count++;
  }
  s_truncated = n > s_hit_count;
  gfree(cwd);

  snprintf(s_title, sizeof(s_title), "%s%s", title,
           s_truncated ? " (truncated)" : "");
  buf = openResultsBuffer();
  if (!buf)
    return;
  renderResults(buf);

  active = splitScreenGetActivePane();
  active->buffer_id = s_results_buffer_id;
  active->cursor_y = buf->y;
  active->cursor_x = 0;
  active->y_offset = 0;
  active->x_offset = 0;
  prefix = find_prefix(SEARCH_PREFIX_NAME);
  E.prefix_state = prefix.prefix_id;
}

// ─── For project-wide replace ───────────────────────────────────────────────

int projectSearchFiles(const char *pattern, const char *root,
                       char ***out_files, int *truncated) {
  char resolved[PATH_MAX];
  char abs[PATH_MAX];
  char *cwd;
  char *output;
  char *saveptr = NULL;
  char *line;
  char *path;
  char *text;
  int line_no;
  char **files = NULL;
  char **grown;
  int n = 0;
  int i;
  int dup;
  size_t rlen;

  *out_files = NULL;
  *truncated = 0;
  if (!pattern || !*pattern)
    return -1;
  if (root && *root)
    snprintf(resolved, sizeof(resolved), "%s", root);
  else {
    cwd = projectRootOrCwd();
    if (!cwd)
      return -1;
    snprintf(resolved, sizeof(resolved), "%s", cwd);
    gfree(cwd);
  }
  rlen = strlen(resolved);
  while (rlen > 1 && resolved[rlen - 1] == '/')
    resolved[--rlen] = '\0';

  // Same search as project-search, but the hits stay out of s_hits: the
  // *search* buffer keeps pointing at its own results. And narrower, since
  // these files get edited: the exact text, in files git tracks (and so can
  // give back).
  output = runSearchEx(pattern, resolved, 0, truncated);
  if (!output)
    return 0;

  for (line = utilStrtok(output, "\n", &saveptr); line;
       line = utilStrtok(NULL, "\n", &saveptr)) {
    if (!parseGrepLine(line, &path, &line_no, &text))
      continue;
    if (os_path_is_absolute(path))
      snprintf(abs, sizeof(abs), "%s", path);
    else
      snprintf(abs, sizeof(abs), "%s/%s", resolved, path);

    // grep lists a file's hits together, but check them all anyway.
    dup = 0;
    for (i = n - 1; i >= 0 && !dup; i--)
      dup = strcmp(files[i], abs) == 0;
    if (dup)
      continue;

    grown = grealloc(files, (size_t)(n + 1) * sizeof(char *));
    if (!grown)
      break;
    files = grown;
    files[n] = utilStrdup(abs);
    if (!files[n])
      break;
    n++;
  }
  gfree(output);

  *out_files = files;
  return n;
}

// ─── Hits as data ───────────────────────────────────────────────────────────

int projectGrep(const char *pattern, const char *root, const int max,
                ProjectGrepHit **out_hits) {
  char resolved[PATH_MAX];
  char abs[PATH_MAX];
  char *cwd;
  char *output;
  char *saveptr = NULL;
  char *line;
  char *path;
  char *text;
  int line_no;
  ProjectGrepHit *hits = NULL;
  ProjectGrepHit *grown;
  int n = 0;
  size_t rlen;
  int truncated;

  *out_hits = NULL;
  if (!pattern || !*pattern || max == 0)
    return pattern && *pattern ? 0 : -1;
  if (root && *root)
    snprintf(resolved, sizeof(resolved), "%s", root);
  else {
    cwd = projectRootOrCwd();
    if (!cwd)
      return -1;
    snprintf(resolved, sizeof(resolved), "%s", cwd);
    gfree(cwd);
  }
  rlen = strlen(resolved);
  while (rlen > 1 && resolved[rlen - 1] == '/')
    resolved[--rlen] = '\0';

  // The same search as project-search, but nothing shown: the hits go back
  // to the caller and *search* keeps its own results. Files not added to
  // git yet are searched too (not the ignored ones): a new file's TODOs
  // are as much the project's as anyone's.
  output = runSearchEx(pattern, resolved, SEARCH_UNTRACKED, &truncated);
  if (!output)
    return 0;

  for (line = utilStrtok(output, "\n", &saveptr); line;
       line = utilStrtok(NULL, "\n", &saveptr)) {
    if ((max > 0 && n >= max) || n >= SEARCH_MAX_HITS)
      break;
    if (!parseGrepLine(line, &path, &line_no, &text))
      continue;
    if (os_path_is_absolute(path))
      snprintf(abs, sizeof(abs), "%s", path);
    else
      snprintf(abs, sizeof(abs), "%s/%s", resolved, path);
    grown = grealloc(hits, (size_t)(n + 1) * sizeof(ProjectGrepHit));
    if (!grown)
      break;
    hits = grown;
    hits[n].abs_path = utilStrdup(abs);
    hits[n].line = line_no;
    hits[n].text = cleanText(text);
    if (!hits[n].abs_path || !hits[n].text) {
      gfree(hits[n].abs_path);
      gfree(hits[n].text);
      break;
    }
    n++;
  }
  gfree(output);
  *out_hits = hits;
  return n;
}

void projectGrepFree(ProjectGrepHit *hits, const int n) {
  int i;
  for (i = 0; i < n; i++) {
    gfree(hits[i].abs_path);
    gfree(hits[i].text);
  }
  gfree(hits);
}

int projectSearchOpenFile(const char *abs_path) {
  int existing = findOpenBufferByPath(abs_path);
  Utf8Char *upath;
  int id;
  if (existing != -1)
    return existing;
  upath = stringToUtf8((unsigned char *)abs_path);
  if (!upath)
    return -1;
  id = bufferCreate(upath, READ_AND_WRITE, FILE_BUFF);
  gfree(upath);
  return id;
}
