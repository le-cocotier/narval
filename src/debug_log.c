/**
 * @file debug_log.c
 * @brief The debug log, in memory from the start (see debug_log.h), plus ~/.narval/debug.log in APP_DEBUG builds.
 * @details A base-layer file: it uses nothing of the editor. The *debug-log* buffer that shows it is debug_view.c.
 */

#include "../include/debug_log.h"

#include <stdio.h>
#include <string.h>

#include "../include/galloc.h"
#include "../include/os.h"
#include "../include/utils.h"

/***********************************************************************************************************************
 *
 *                                                 ~/.narval/debug.log
 *
 **********************************************************************************************************************/

#ifdef APP_DEBUG
static const char *debugLogPath(void) {
  static char path[OS_PATH_MAX];
  if (!path[0])
    snprintf(path, sizeof(path), "%s/debug.log", utilNarvalDir());
  return path;
}

/**
 * @brief Opens (once) and returns the debug log file.
 * @details Never stderr: this process's stderr is the terminal it draws
 * its UI on. Truncated on open so each run starts its own log, and
 * flushed after every line so a crash or a hang doesn't lose the lines
 * right before it.
 */
static FILE *s_file = NULL;
static int s_file_tried = 0;

static FILE *debugLogFile(void) {
  if (!s_file_tried) {
    s_file_tried = 1;
    s_file = fopen(debugLogPath(), "w");
    if (s_file) {
      setvbuf(s_file, NULL, _IOLBF, 0);
      os_hand_back(debugLogPath());
    }
  }
  return s_file;
}

static void fileWriteV(const char *level, const char *fmt, va_list ap) {
  FILE *f = debugLogFile();
  long long ms;
  if (!f)
    return;
  // Timed like *debug-log*: from the start of the process.
  ms = os_monotonic_ms() - logStartMs();
  fprintf(f, "[%5lld.%03lld] ", ms / 1000, ms % 1000);
  if (level)
    fprintf(f, "%s: ", level);
  vfprintf(f, fmt, ap);
  fputc('\n', f);
  fflush(f);
}
#endif

void appDebugClose(void) {
#ifdef APP_DEBUG
  // Stays closed: lines after this go nowhere on disk.
  if (s_file)
    fclose(s_file);
  s_file = NULL;
  s_file_tried = 1;
#endif
}

const char *appDebugLogPath(void) {
#ifdef APP_DEBUG
  return debugLogFile() ? debugLogPath() : NULL;
#else
  return NULL;
#endif
}

void appTrace(const char *fmt, ...) {
#ifdef APP_DEBUG
  va_list ap;
  va_start(ap, fmt);
  fileWriteV(NULL, fmt, ap);
  va_end(ap);
#endif
  (void)fmt;
}

/***********************************************************************************************************************
 *
 *                                                 In memory
 *
 **********************************************************************************************************************/

typedef struct {
  LogEntry entries[DEBUG_LOG_KEEP];
  int start; // oldest
  int count;
} Ring;

// 0: errors, warnings, info. 1: debug.
static Ring s_rings[2];
static unsigned long s_seq = 0;
static long long s_start_ms = -1;
static int s_closed = 0;

static const char *const s_level_names[] = {"error", "warn", "info", "debug"};

const char *logLevelName(const LogLevel level) {
  if (level < LOG_ERROR || level > LOG_DEBUG)
    return "?";
  return s_level_names[level];
}

int logLevelFromName(const char *name) {
  int i;
  if (!name)
    return -1;
  for (i = 0; i <= LOG_DEBUG; i++)
    if (strcmp(name, s_level_names[i]) == 0)
      return i;
  if (strcmp(name, "warning") == 0)
    return LOG_WARN;
  return -1;
}

long long logStartMs(void) {
  if (s_start_ms < 0)
    s_start_ms = os_monotonic_ms();
  return s_start_ms;
}

unsigned long logLastSeq(void) { return s_seq; }

/**
 * @brief `text` as one line: control characters (a message's own "\n",
 * a tab) as spaces, trailing ones dropped, cut on a character boundary.
 */
static char *oneLine(const char *text) {
  size_t n = strlen(text);
  size_t cut;
  size_t i;
  char *out;
  int cut_short = 0;
  while (n > 0 && ((unsigned char)text[n - 1] < 0x20 || text[n - 1] == ' '))
    n--;
  if (n > DEBUG_LOG_TEXT_MAX) {
    cut = DEBUG_LOG_TEXT_MAX;
    while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80)
      cut--;
    n = cut;
    cut_short = 1;
  }
  out = galloc(n + (cut_short ? sizeof("…") : 1));
  if (!out)
    return NULL;
  for (i = 0; i < n; i++)
    out[i] = (unsigned char)text[i] < 0x20 || text[i] == 0x7f ? ' ' : text[i];
  out[n] = '\0';
  if (cut_short)
    strcat(out, "…");
  return out;
}

static void keep(const LogLevel level, const char *text) {
  Ring *ring = &s_rings[level == LOG_DEBUG ? 1 : 0];
  LogEntry *slot;
  char *line = oneLine(text);
  if (!line)
    return;
  if (ring->count == DEBUG_LOG_KEEP) {
    slot = &ring->entries[ring->start];
    gfree(slot->text);
    ring->start = (ring->start + 1) % DEBUG_LOG_KEEP;
    ring->count--;
  }
  slot = &ring->entries[(ring->start + ring->count) % DEBUG_LOG_KEEP];
  slot->seq = ++s_seq;
  slot->ms = os_monotonic_ms() - logStartMs();
  slot->level = level;
  slot->text = line;
  ring->count++;
}

void logMessageV(const LogLevel level, const char *fmt, va_list ap) {
  char text[2048];
#ifdef APP_DEBUG
  va_list copy;
  va_copy(copy, ap);
  fileWriteV(logLevelName(level), fmt, copy);
  va_end(copy);
#endif
  if (s_closed)
    return;
  logStartMs();
  vsnprintf(text, sizeof(text), fmt, ap);
  keep(level < LOG_ERROR || level > LOG_DEBUG ? LOG_DEBUG : level, text);
}

void logMessage(const LogLevel level, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  logMessageV(level, fmt, ap);
  va_end(ap);
}

void appDebug(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  logMessageV(LOG_DEBUG, fmt, ap);
  va_end(ap);
}

static const LogEntry *ringAt(const Ring *ring, const int i) {
  return &ring->entries[(ring->start + i) % DEBUG_LOG_KEEP];
}

// The index of the first entry after `seq` (entries are in seq order).
static int ringFirstAfter(const Ring *ring, const unsigned long seq) {
  int lo = 0;
  int hi = ring->count;
  int mid;
  while (lo < hi) {
    mid = (lo + hi) / 2;
    if (ringAt(ring, mid)->seq <= seq)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo;
}

void logForEach(const unsigned long after_seq, const LogLevel max_level,
                int (*fn)(const LogEntry *entry, void *data), void *data) {
  const Ring *main = &s_rings[0];
  const Ring *debug = &s_rings[1];
  int i = ringFirstAfter(main, after_seq);
  int j = max_level >= LOG_DEBUG ? ringFirstAfter(debug, after_seq) : debug->count;
  const LogEntry *a;
  const LogEntry *b;
  const LogEntry *next;

  // Merged back into the order they were logged in.
  while (i < main->count || j < debug->count) {
    a = i < main->count ? ringAt(main, i) : NULL;
    b = j < debug->count ? ringAt(debug, j) : NULL;
    if (a && (!b || a->seq < b->seq)) {
      next = a;
      i++;
    } else {
      next = b;
      j++;
    }
    if (next->level > max_level)
      continue;
    if (fn(next, data))
      return;
  }
}

void logFormatEntry(const LogEntry *entry, char *out, const size_t size) {
  snprintf(out, size, "[%5lld.%03lld] %-5s %s", entry->ms / 1000, entry->ms % 1000,
           logLevelName(entry->level), entry->text ? entry->text : "");
}

void logClear(void) {
  int r;
  int i;
  for (r = 0; r < 2; r++) {
    for (i = 0; i < s_rings[r].count; i++)
      gfree(ringAt(&s_rings[r], i)->text);
    s_rings[r].start = 0;
    s_rings[r].count = 0;
  }
}

void debugLogFree(void) {
  logClear();
  s_closed = 1;
}
