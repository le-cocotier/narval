#include "core/editor_op.h"
#include "core/init.h"
#include "core/autosave.h"
#include "core/file_io.h"
#include "process/async_process.h"
#include "base/galloc.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "term/ansi_parser.h"
#include "buffer/buffer.h"
#include "buffer/syntax_highlighter.h"
#include "buffer/fold.h"
#include "builtins/builtins.h"
#include "lsp/completion.h"
#include "lsp/word_completion.h"
#include "project/word_index.h"
#include "lsp/lsp_compile.h"
#include "lsp/lsp_highlight.h"
#include "lsp/lsp_install.h"
#include "dap/dap.h"
#include "core/data.h"
#include "diagnostics/debug_view.h"
#include "core/input.h"
#include "core/lisp_gc.h"
#include "core/output.h"
#include "project/compile.h"
#include "project/project.h"
#include "project/session.h"
#include "project/project_search.h"
#include "process/pty_session.h"
#include "ui/split_screen.h"
#include "core/terminal.h"
#include "base/utf8.h"
#include "base/utils.h"

extern EditorConfig E;

/**
 * @brief Sets a temporary status message for display
 * @details Formats and stores a message that will be displayed in the message
 * bar for 5 seconds. Uses printf-style variable argument formatting.
 * @param fmt Printf-style format string
 * @param ... Variable arguments for format string
 * @note Updates global editor state E (status_msg, status_msg_time)
 * @see editorDrawMessageBar()
 */
static void setStatusV(const int logged, const char *fmt, va_list ap) {
  // A plain array: nothing to free at exit. Compared on its first bytes.
  static char s_last_logged[256] = "";
  char *msg;
  utf8VaPrintf(E.status_msg, PATH_MAX, fmt, ap);
  E.status_msg_time = time(NULL);
  if (!*E.status_msg[0].character)
    return;
  msg = (char *)utf8ToString(E.status_msg);
  if (!msg)
    return;
  // No screen in batch mode (narval --sync-packages): print it instead.
  if (E.batch) {
    printf("%s\n", msg);
    fflush(stdout);
  }
  if (logged && strncmp(s_last_logged, msg, sizeof(s_last_logged) - 1) != 0) {
    logInfo("[status] %s", msg);
    snprintf(s_last_logged, sizeof(s_last_logged), "%s", msg);
  }
  gfree(msg);
}

void editorSetStatusMessage(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  setStatusV(1, fmt, ap);
  va_end(ap);
}

void editorShowStatus(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  setStatusV(0, fmt, ap);
  va_end(ap);
}

/**
 * @brief Moves the cursor based on arrow key input
 * @details Updates cursor position (E.cursor_x, E.cursor_y) based on the given
 * key direction. Handles line wrapping and boundary conditions. Prevents cursor
 * from exceeding line lengths.
 * @param key The arrow key code (ARROW_UP, ARROW_DOWN, ARROW_LEFT, ARROW_RIGHT)
 * @return 1 if cursor movement was valid, 0 if cursor was constrained to line
 * boundary
 * @note Updates global editor state E
 */
int editorMoveCursor(const int key) {
  const EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = bufferFindById(active->buffer_id);
  const Row *row;
  int column;
  int target;
  if (!buf || buf->y >= buf->numrows) {
    if (key == ARROW_UP && buf && buf->y > 0) {
      buf->y = buf->numrows > 0 ? buf->numrows - 1 : 0;
      buf->x = 0;
    }
    return 1;
  }
  row = &buf->row[buf->y];
  if (buf->x > row->size)
    buf->x = row->size;
  switch (key) {
  case ARROW_RIGHT:
    if (row && buf->x < row->size) {
      buf->x++;
      // Combining marks belong to the character before them: step over
      // them so the cursor never sits between a letter and its accent.
      while (buf->x < row->size && utf8CharWidth(&row->characters[buf->x]) == 0)
        buf->x++;
    } else if (row && foldNextVisible(buf, buf->y) < buf->numrows) {
      buf->y = foldNextVisible(buf, buf->y); // past the rows a fold hides
      buf->x = 0;
    }
    break;
  case ARROW_DOWN:
  case ARROW_UP:
    // The next line on screen: a collapsed fold counts as its header.
    target = key == ARROW_DOWN ? foldNextVisible(buf, buf->y) : foldPrevVisible(buf, buf->y);
    if (target >= 0 && target < buf->numrows) {
      // Keep the screen column, not the character index: with wide
      // characters on either line the two differ.
      column = utf8ColumnOf(row->characters, row->size, buf->x);
      buf->y = target;
      row = &buf->row[buf->y];
      buf->x = utf8IndexAtColumn(row->characters, row->size, column);
    }
    break;
  case ARROW_LEFT:
    if (buf->x != 0) {
      --buf->x;
      while (buf->x > 0 && utf8CharWidth(&row->characters[buf->x]) == 0)
        --buf->x;
    } else if (foldPrevVisible(buf, buf->y) >= 0) {
      buf->y = foldPrevVisible(buf, buf->y);
      buf->x = buf->row[buf->y].size;
    }
    break;
  default:
    break;
  }
  return 1;
}

// What was cut or copied last, kept here as well: over SSH or without a
// clipboard tool (xclip, wl-clipboard) the system clipboard takes nothing,
// and CTRL-k then CTRL-y lost the text.
static char *s_kill;         // galloc'd, NULL until something is cut
static int s_kill_only;      // the system clipboard refused it
static char *s_stale_system; // what the system clipboard held then

// The system clipboard (os_clipboard_*), as galloc'd text the callers
// gfree(). Line endings are LF on our side whatever the platform uses.
// narval's own copy stands in when the system has nothing to give, or still
// holds what it did before it refused the last cut.
char *editorGetClipboard(void) {
  char *text = os_clipboard_get();
  if (!s_kill)
    return text;
  if (text && text[0] &&
      (!s_kill_only || !s_stale_system || strcmp(text, s_stale_system) != 0))
    return text;
  gfree(text);
  return utilStrdup(s_kill);
}

void editorSetClipboard(const char *text, const int len) {
  if (!text || len <= 0)
    return;
  gfree(s_kill);
  s_kill = galloc((size_t)len + 1);
  if (s_kill) {
    memcpy(s_kill, text, (size_t)len);
    s_kill[len] = '\0';
  }
  s_kill_only = os_clipboard_set(text, (size_t)len) != 0;
  gfree(s_stale_system);
  s_stale_system = s_kill_only ? os_clipboard_get() : NULL;
}

void editorWatchStreams(RunLoopWatch *w, OsStream **streams, int *n_streams,
                        const int max) {
  int first_buffer_id;
  struct buffer_t *b;
  int i;

  w->n_terminals = 0;
  w->first_terminal = *n_streams;
  if (E.buffers != NULL) {
    first_buffer_id = E.buffers->buffer_id;
    b = E.buffers;
    do {
      if (b->type == TERMINAL_BUFF && b->pty &&
          w->n_terminals < RUN_LOOP_MAX_TERMINALS && *n_streams < max) {
        w->terminals[w->n_terminals++] = b;
        streams[(*n_streams)++] = ptySessionOutput(b);
      }
      b = b->next;
    } while (b->buffer_id != first_buffer_id);
  }

  for (i = 0; i < E.number_of_lsp_clients; i++) {
    w->lsp_index[i] = -1;
    if (E.constantes.LSP && E.lsp_clients[i]->proc && *n_streams < max) {
      w->lsp_index[i] = *n_streams;
      streams[(*n_streams)++] = os_proc_output(E.lsp_clients[i]->proc);
    }
  }

  w->dap_first = *n_streams;
  w->dap_count = dapStreams(streams + *n_streams, max - *n_streams);
  *n_streams += w->dap_count;

  *n_streams += asyncProcessStreams(streams + *n_streams, max - *n_streams);
  *n_streams += compileStreams(streams + *n_streams, max - *n_streams);
  // Read by their ticks (editorTick()); here they only end the wait.
  *n_streams += projectSearchStreams(streams + *n_streams, max - *n_streams);
  *n_streams += wordIndexStreams(streams + *n_streams, max - *n_streams);
}

int editorWaitMs(void) {
  return projectSearchBusy() || wordIndexBusy() ? 10 : 50;
}

// TERMINAL-SCROLLBACK for `b`: that of the project it was opened in, whatever
// project is current when its output arrives.
static int scrollbackLimit(const struct buffer_t *b) {
  const int i = b->term_state.owner_project - 1;
  if (i >= 0 && i < E.number_of_projects && !E.projects[i].removed)
    return E.projects[i].constantes.TERMINAL_SCROLLBACK;
  return E.global_constantes.TERMINAL_SCROLLBACK;
}

// A terminal dropped its oldest `n` rows (TERMINAL-SCROLLBACK): the panes
// showing it keep their place in what's left, and the comment states cached
// by row number are scanned again.
static void panesRowsDropped(struct buffer_t *b, const int n) {
  EditorPane *pane;
  int i;
  for (i = 0; i < E.layout.num_panes; i++) {
    pane = &E.layout.panes[i];
    if (pane->buffer_id == b->buffer_id)
      pane->y_offset = pane->y_offset > n ? pane->y_offset - n : 0;
    if (pane->saved_buffer_id == b->buffer_id)
      pane->saved_y = pane->saved_y > n ? pane->saved_y - n : 0;
  }
  b->cursor_left_y = b->cursor_left_y > n ? b->cursor_left_y - n : 0;
  syntaxHighlighterInvalidateAfter(b, -1);
  os_heap_release(); // the dropped rows' memory, a batch at a time
}

void editorHandleStreams(const RunLoopWatch *w, const int *ready) {
  struct buffer_t *b;
  TermScreen screen;
  unsigned char chunk[4096];
  long n;
  int i;
  long dropped;
  int n_exited = 0;
  char *exited_names[RUN_LOOP_MAX_TERMINALS];
  int exited_codes[RUN_LOOP_MAX_TERMINALS];

  for (i = 0; i < w->n_terminals; i++) {
    if (!ready[w->first_terminal + i])
      continue;
    b = w->terminals[i];
    b->term_state.scrollback_max = scrollbackLimit(b);
    dropped = b->term_state.rows_dropped;
    while ((n = os_stream_read(ptySessionOutput(b), chunk, sizeof(chunk), 0)) > 0) {
      bufferTermScreen(b, &screen);
      ansiParserFeed(&screen, chunk, (size_t)n);
      b->x = ansiParserCursorIndex(&screen);
      b->y = b->term_state.cursor_y;
    }
    if (b->term_state.rows_dropped != dropped)
      panesRowsDropped(b, (int)(b->term_state.rows_dropped - dropped));
    // The shell has exited: release it. The buffer keeps showing what
    // it last drew. "terminal-exited" hears of it once every terminal is
    // read: a hook may open or close terminals, which w->terminals holds.
    if (n < 0) {
      exited_codes[n_exited] = ptySessionExitCode(b, 200);
      exited_names[n_exited] = (char *)utf8ToString(b->filename);
      if (exited_names[n_exited])
        n_exited++;
      ptySessionClose(b);
    }
  }
  for (i = 0; i < n_exited; i++) {
    // (terminal-exited "name" exit-code): -1 when the code is unknown.
    runHooks("terminal-exited",
             lisp_cons(lisp_make_string2(exited_names[i], E.ctx),
                       lisp_cons(lisp_make_int(exited_codes[i]), lisp_null(), E.ctx), E.ctx));
    gfree(exited_names[i]);
  }

  // number_of_lsp_clients can't have changed since the streams were
  // collected: clients are only added from key handling, after this.
  for (i = 0; i < E.number_of_lsp_clients; i++)
    if (w->lsp_index[i] >= 0 && ready[w->lsp_index[i]])
      lspPoll(E.lsp_clients[i]);

  for (i = 0; i < w->dap_count; i++)
    if (ready[w->dap_first + i]) {
      dapPoll(); // reads every session that has something
      break;
    }

  // Before keys: a finished process's callback (e.g. a refresh after
  // a push) should land before the next keystroke acts on its buffer.
  asyncProcessPoll();
  compilePoll(); // the build's output, a bounded amount per pass
}

void editorTick(void) {
  // Runs every ~50ms tick regardless of what woke the wait up, so a
  // scheduled completion request fires shortly after its debounce
  // deadline passes even if the user has stopped typing entirely.
  // Whatever a language server couldn't take yet (os_proc_write()), even
  // with LSP since turned off: a server still running gets it.
  lspFlushWrites();
  if (E.constantes.LSP) {
    lspCompletionDebounceTick();
    lspSyncDebounceTick();
    lspCompileTick();
    lspDecorationsTick();
    lspHighlightTick();
    lspInstallTick();
  }
  // Word completion needs no language server.
  wordCompletionTick();
  wordIndexTick();
  projectSearchTick();
  dapTick();
  autosaveTick();
  sessionTick();
  fileCheckDiskChanges();
  // A build whose program has ended but whose pipe a child still holds.
  compilePoll();
  // Last: shows what the ticks above logged.
  debugLogTick();
}

void editorCloseTerminals(void) {
  int first_buffer_id;
  struct buffer_t *b;
  if (E.buffers == NULL)
    return;
  first_buffer_id = E.buffers->buffer_id;
  b = E.buffers;
  do {
    if (b->type == TERMINAL_BUFF)
      ptySessionClose(b);
    b = b->next;
  } while (b->buffer_id != first_buffer_id);
}

void editorApplyScreenSize(const int rows, const int cols) {
  const int old_rows = E.screenrows;
  const int old_cols = E.screencols;
  E.screenrows = rows - 2;
  E.screencols = cols;
  if (E.screenrows < 1)
    E.screenrows = 1;
  if (E.screencols < 1)
    E.screencols = 1;
  splitScreenResize(old_rows, old_cols);
  // Every pane's terminal, not just the active one: a terminal sitting in
  // the other half of a split is just as affected by the window changing
  // size, and used to keep the size it was spawned with for the rest of
  // the session.
  splitScreenSyncTerminalSizes();
}

void editorRunLoop(void) {
  // Polled every tick instead of driven by SIGWINCH: nothing ever actually
  // installed a WINCH handler (editorInstallSignalHandlers(), which used
  // to live here, was never called from main()), so resizing silently did
  // nothing at all. The 50ms wait timeout below already bounds how often
  // this loop comes back around, so comparing the terminal's actual size
  // against what was last seen catches a resize within one tick —
  // dynamically, and without depending on signal delivery semantics that
  // vary across terminals and platforms (Windows has no SIGWINCH at all).
  int last_rows = 0, last_cols = 0;
  int rows;
  int cols;
  OsStream *streams[RUN_LOOP_MAX_STREAMS];
  int ready[RUN_LOOP_MAX_STREAMS];
  RunLoopWatch watch;
  int n_streams;
  int drawn = 0;
  // The size the editor was laid out for, not the screen's size now: a
  // resize while a prompt held the screen before this loop first ran
  // (clangd's install question, at startup) is still a resize.
  last_rows = E.screenrows + 2;
  last_cols = E.screencols;

  while (!E.exit_requested) {
    // Between two ticks no Lisp value is held in a C local, and no key
    // binding is running: where (config-reload) does its work.
    editorRunPendingConfigReload();
    lispGcMaybeCollect();

    if (getWindowSize(&rows, &cols) == 0 &&
        (rows != last_rows || cols != last_cols)) {
      last_rows = rows;
      last_cols = cols;
      editorApplyScreenSize(rows, cols);
    }

    // The active pane may have moved to another project's buffer.
    projectSyncActive();

    // The first frame comes before the first wait: drawn only after it,
    // the screen stayed blank for a whole tick (50 ms, most of the time
    // narval took to start).
    if (!drawn) {
      drawn = 1;
      editorRefreshScreen();
    }

    // Everything there is to wait for: keys first (index 0), then each
    // terminal pane's shell, the language server, background processes.
    n_streams = 0;
    streams[n_streams++] = os_term_input();
    editorWatchStreams(&watch, streams, &n_streams, RUN_LOOP_MAX_STREAMS);

    if (screenWait(streams, n_streams, editorWaitMs(), ready) > 0) { // 50ms tick
      editorHandleStreams(&watch, ready);
      if (ready[0])
        editorProcessKeypress();
    }

    editorTick();

    // A keypress handled above may have requested the exit; drawing one
    // more frame here would just repaint the UI we're about to leave.
    if (E.exit_requested)
      break;

    editorRefreshScreen();
  }

  // Clean shutdown: close any live shells before exiting
  editorCloseTerminals();
  terminalRestore();
}

char *editorGetCwd(void) {
  if (E.cwd && E.cwd[0])
    return gstrdup(E.cwd);
  return os_getcwd();
}
