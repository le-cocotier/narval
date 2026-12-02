/**
 * @file debug_view.c
 * @brief The *debug-log* buffer: the debug log of debug_log.c shown, followed and filtered in the editor.
 */

#include "../include/debug_view.h"

#include <stdio.h>

#include "../include/buffer.h"
#include "../include/builtins.h"
#include "../include/data.h"
#include "../include/debug_log.h"
#include "../include/editor_op.h"
#include "../include/galloc.h"
#include "../include/split_screen.h"
#include "../include/utf8.h"

extern EditorConfig E;

/***********************************************************************************************************************
 *
 *                                                 The *debug-log* buffer
 *
 **********************************************************************************************************************/

static int s_buffer_id = -1;
static unsigned long s_shown_seq = 0;
static LogLevel s_shown_level = LOG_DEBUG;

LogLevel debugLogShownLevel(void) { return s_shown_level; }

typedef struct {
  Buffer *buf;
  unsigned long last;
} AppendState;

static int appendOne(const LogEntry *entry, void *data) {
  AppendState *state = data;
  char line[DEBUG_LOG_TEXT_MAX + 64];
  Utf8Char *u;
  logFormatEntry(entry, line, sizeof(line));
  u = stringToUtf8((unsigned char *)line);
  if (u) {
    bufferInsertRow(state->buf, state->buf->numrows, u, utf8StringLen(u) - 1);
    gfree(u);
  }
  return 0;
}

unsigned long debugLogAppendTo(Buffer *buf, const unsigned long after_seq,
                               const LogLevel max_level) {
  AppendState state;
  state.buf = buf;
  logForEach(after_seq, max_level, appendOne, &state);
  buf->dirty = 0;
  // Every seq up to the last one has been looked at, shown or not.
  return logLastSeq() > after_seq ? logLastSeq() : after_seq;
}

static Buffer *logBuffer(void) {
  Buffer *buf = bufferFindById(s_buffer_id);
  return buf && buf->type == EXPLORER_BUFF ? buf : NULL;
}

static void clearRows(Buffer *buf) {
  int i;
  for (i = 0; i < buf->numrows; i++)
    bufferFreeRow(&buf->row[i]);
  gfree(buf->row);
  buf->row = NULL;
  buf->numrows = 0;
  buf->x = 0;
  buf->y = 0;
}

static void render(Buffer *buf) {
  clearRows(buf);
  s_shown_seq = debugLogAppendTo(buf, 0, s_shown_level);
  buf->y = buf->numrows > 0 ? buf->numrows - 1 : 0;
}

void debugLogOpen(const LogLevel max_level) {
  Buffer *buf = logBuffer();
  EditorPane *active;
  struct prefix_t prefix;
  Utf8Char *name;

  if (!buf) {
    name = stringToUtf8((unsigned char *)DEBUG_LOG_BUFFER_NAME);
    if (!name)
      return;
    s_buffer_id = bufferCreate(name, READ_ONLY, EXPLORER_BUFF);
    gfree(name);
    buf = logBuffer();
    if (!buf)
      return;
    snprintf(buf->focus_prefix, sizeof(buf->focus_prefix), "%s", DEBUG_LOG_PREFIX_NAME);
  }
  s_shown_level = max_level;
  render(buf);

  active = splitScreenGetActivePane();
  active->buffer_id = s_buffer_id;
  active->shown_buffer_id = -1;
  prefix = find_prefix(DEBUG_LOG_PREFIX_NAME);
  if (prefix.prefix_id != -1)
    E.prefix_state = prefix.prefix_id;
  editorSetStatusMessage("*debug-log*: %s and above. l level, c clear, CTRL-x leave",
                         logLevelName(s_shown_level));
}

void debugLogTick(void) {
  Buffer *buf;
  int at_end;
  if (logLastSeq() == s_shown_seq)
    return;
  buf = logBuffer();
  if (!buf) {
    s_shown_seq = logLastSeq();
    return;
  }
  at_end = buf->y >= buf->numrows - 1;
  // The kept lines are bounded, the buffer would not be: start again
  // from what's kept once it has grown well past that.
  if (buf->numrows > 2 * DEBUG_LOG_KEEP + DEBUG_LOG_KEEP / 2) {
    render(buf);
    return;
  }
  s_shown_seq = debugLogAppendTo(buf, s_shown_seq, s_shown_level);
  if (at_end)
    buf->y = buf->numrows > 0 ? buf->numrows - 1 : 0;
}

void debugLogCycleLevel(void) {
  Buffer *buf = logBuffer();
  s_shown_level = s_shown_level == LOG_ERROR ? LOG_DEBUG : (LogLevel)(s_shown_level - 1);
  if (buf)
    render(buf);
  editorSetStatusMessage("*debug-log*: %s and above", logLevelName(s_shown_level));
}

void debugLogClearBuffer(void) {
  Buffer *buf = logBuffer();
  logClear();
  if (buf)
    render(buf);
  editorSetStatusMessage("*debug-log* cleared");
}
