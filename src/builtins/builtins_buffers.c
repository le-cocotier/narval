/**
 * @file builtins_buffers.c
 * @brief Lisp builtins for buffers, panes and what shows them
 * @details Opening, saving and killing buffers, switching between buffers and
 * between panes, scratch and explorer buffers, terminal panes (editor-open-terminal,
 * terminal-run), the generic prompt and the list popup.
 */

#include "builtins/builtins.h"
#include "buffer/buffer.h"
#include "ui/buffer_switcher.h"
#include "base/define.h"
#include "core/editor_op.h"
#include "ui/file_finder.h"
#include "core/file_io.h"
#include "base/galloc.h"
#include "core/input.h"
#include "ui/list_popup.h"
#include "os/os.h"
#include "project/project.h"
#include "base/project_files.h"
#include "process/pty_session.h"
#include "ui/split_screen.h"
#include "base/utils.h"
#include "core/data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/***********************************************************************************************************************
 *
 *                                                 extern definitions
 *
 **********************************************************************************************************************/

extern EditorConfig E;

/***********************************************************************************************************************
 *
 *                                                 functions definitions
 *
 **********************************************************************************************************************/

/**
 * @brief (editor-split-screen-vertical) — splits the active pane
 * left/right.
 * @details Used to rebuild the layout as exactly two panes showing
 * E.buffers and E.buffers->next, which capped the editor at two panes and
 * needed two buffers open to do anything at all. It now subdivides
 * whichever pane is active, so it composes to any number of panes and
 * works with a single buffer open — the new pane starts on the same
 * buffer, and CTRL-x ARROW-RIGHT / CTRL-x b changes it.
 */
Lisp l_editorSplitScreenVertical(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  splitScreenSplitActive(SPLIT_VERTICAL);
  return lisp_null();
}

/**
 * @brief (editor-split-screen-horizontal) — splits the active pane
 * top/bottom.
 * @details The horizontal counterpart existed in split_screen.c from the
 * start but was never registered as a builtin, so there was no way to
 * reach it from a keybind or M-x — the screen could only ever be split
 * one way.
 */
Lisp l_editorSplitScreenHorizontal(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  splitScreenSplitActive(SPLIT_HORIZONTAL);
  return lisp_null();
}

Lisp l_editorSave(Lisp args, LispError *e, LispContext ctx) {
  appDebug("[EDITOR SAVE]");
  editorSave();
  return lisp_null();
}

/**
 * @brief Lisp function: generic interactive text prompt
 * @details (editor-prompt "message: %u" placeholder path-mode?) — shows
 * `message` on the status line (its one required "%u" is where the
 * in-progress input renders live, exactly like editor-open-file's
 * "Open : %u" or M-x's "M-x: %u") and returns whatever the user typed,
 * or #f if they pressed ESC. `placeholder` pre-fills the input ("" for
 * none); when `path-mode?` is true, TAB completes filesystem paths
 * against it, same as editor-open-file.
 *
 * This is the same primitive editor-open-file/execute-command/lsp-rename
 * are each already built on internally (editorPrompt() in input.c) —
 * exposed generically so a package (e.g. explorer, asking where to root
 * itself when it can't find a project) can ask its own question without
 * needing a dedicated C builtin for it.
 * @param args Lisp list of 3 arguments: (message placeholder path-mode?)
 * @return Lisp string, or #f if cancelled
 */
Lisp editorPromptLisp(Lisp args, LispError *e, LispContext ctx) {
  const char *prompt = lisp_string(lisp_car(args));
  const char *placeholder_str;
  int path_mode;
  Utf8Char *placeholder;
  Utf8Char *result;
  char *result_str;
  Lisp out;
  args = lisp_cdr(args);
  placeholder_str = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  path_mode = lisp_is_true(lisp_car(args));

  placeholder = placeholder_str[0]
                    ? stringToUtf8((unsigned char *)placeholder_str)
                    : NULL;
  result = editorPrompt((char *)prompt, placeholder, (char)path_mode);
  gfree(placeholder);

  if (!result)
    return lisp_make_bool(0); // ESC / cancelled

  result_str = (char *)utf8ToString(result);
  gfree(result);
  out = lisp_make_string2(result_str, ctx);
  gfree(result_str);
  return out;
}

/**
 * @brief Lisp function to open a file
 * @details Prompts user for filename and opens the file for editing.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Updates global editor state E
 * @see editorOpen()
 * @see editorPrompt()
 */
Lisp editorOpenFile(Lisp args, LispError *e, LispContext ctx) {
  Utf8Char *pwd;
  char *slashed;
  Utf8Char *filename;
  EditorPane *active;
  char *cwd;
  appDebug("[EDITOR OPEN FILE]\n");
  // The current project's root as the starting point, else the working
  // directory (getcwd, not $PWD, which Windows shells don't set).
  cwd = projectRootOrCwd();
  // With a trailing slash, so typing a name right away completes inside
  // the directory instead of appending to its name.
  slashed = utilFormat("%s%s", cwd ? cwd : "",
                       (cwd && cwd[0] && cwd[strlen(cwd) - 1] != '/' &&
                        cwd[strlen(cwd) - 1] != '\\') ? "/" : "");
  gfree(cwd);
  pwd = stringToUtf8((unsigned char *)(slashed ? slashed : ""));
  gfree(slashed);
  filename = editorPrompt("Open : %u", pwd, 1);
  if (filename) {
    active = splitScreenGetActivePane();
    active->buffer_id = bufferCreate(filename, READ_AND_WRITE, FILE_BUFF);
  }
  gfree(pwd);
  gfree(filename);

  return lisp_null();
}

/**
 * @brief Lisp function to jump straight to the editor's own config file
 * @details (editor-open-config) opens ~/.narval/config/init.lisp (the
 * exact path E.init_file_path was already resolved to at startup) in
 * the active pane — no prompt, unlike editor-open-file.
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp editorOpenConfig(Lisp args, LispError *e, LispContext ctx) {
  Utf8Char *path = stringToUtf8((unsigned char *)E.init_file_path);
  EditorPane *active = splitScreenGetActivePane();
  active->buffer_id = bufferCreate(path, READ_AND_WRITE, FILE_BUFF);
  gfree(path);
  return lisp_null();
}

/**
 * @brief Lisp function to open a file at a given path, no prompt
 * @details (editor-open-file-path path) — same as editor-open-file but
 * takes the path as a string argument instead of prompting for one.
 * Opens in the active pane. Lets Lisp code (e.g. the file-explorer
 * package) open a file it already knows the path to.
 * @param args Lisp list of 1 argument: (path)
 * @return lisp_null()
 */
Lisp editorOpenFilePath(const Lisp args, LispError *e, LispContext ctx) {
  const char *path_str = lisp_string(lisp_car(args));
  Utf8Char *path = stringToUtf8((unsigned char *)path_str);
  EditorPane *active = splitScreenGetActivePane();
  active->buffer_id = bufferCreate(path, READ_AND_WRITE, FILE_BUFF);
  gfree(path);
  return lisp_null();
}

/**
 * @brief Lisp function to list every open buffer
 * @details (list-buffers) — one (label . id) pair per buffer, in the same
 * "<id>: <filename>[ *]" format and iteration order the CTRL-x b popup
 * (buffer_switcher.c) already draws, so a Lisp-driven picker built on
 * (editor-list-popup ...) + this looks identical to it — just add
 * filterable? #t for the live-search version that popup doesn't have.
 * A snapshot, unlike buffer_switcher.c's own live E.buffers walk: fine
 * here since editor-list-popup's items are captured once when it opens,
 * same as every other picker built on it.
 * @param args Lisp arguments (unused)
 * @return Lisp list of (label . id) pairs
 */
Lisp l_listBuffers(Lisp args, LispError *e, LispContext ctx) {
  Lisp head;
  Lisp tail;
  int first_buffer_id;
  struct buffer_t *b;
  char *filename;
  char line[PATH_MAX + 32];
  Lisp pair;
  Lisp cell;
  (void)args;
  (void)e;
  if (E.buffers == NULL)
    return lisp_null();

  head = lisp_null();
  tail = lisp_null();

  first_buffer_id = E.buffers->buffer_id;
  b = E.buffers;
  do {
    filename = (char *)utf8ToString(b->filename);
    snprintf(line, sizeof(line), "%d: %s%s", b->buffer_id,
             (filename && filename[0]) ? filename : "[No Name]",
             b->dirty ? " *" : "");
    gfree(filename);

    pair = lisp_cons(lisp_make_string2(line, ctx), lisp_make_int(b->buffer_id),
                     ctx);
    cell = lisp_cons(pair, lisp_null(), ctx);
    if (lisp_is_null(head))
      head = cell;
    else
      lisp_set_cdr(tail, cell);
    tail = cell;

    b = b->next;
  } while (b->buffer_id != first_buffer_id);

  return head;
}

/**
 * @brief Lisp function to switch the active pane to a specific buffer
 * @details (editor-switch-to-buffer buffer-id) — a direct, non-interactive
 * counterpart to editor-switch-buffer-popup, for Lisp code that already
 * knows which buffer it wants (e.g. after editor-scratch-open).
 * @param args Lisp list of 1 argument: (buffer-id)
 * @return lisp_null()
 */
Lisp editorSwitchToBuffer(const Lisp args, LispError *e, LispContext ctx) {
  const int buffer_id = (int)lisp_int(lisp_car(args));
  bufferSwitch(buffer_id);
  return lisp_null();
}

/**
 * @brief Lisp function to kill a buffer
 * @details (editor-kill-buffer [buffer-id]) — kills the given buffer, or
 * the active pane's one when called with no argument (CTRL-x k). See
 * bufferClose() for what "kill" covers: confirmation for unsaved files and
 * live terminals, panes switching to another buffer, the "buffer-killed"
 * hook.
 * @return #t if the buffer was killed, #f if refused or cancelled
 */
Lisp editorKillBuffer(Lisp args, LispError *e, LispContext ctx) {
  int buffer_id;
  (void)e;
  (void)ctx;
  buffer_id = lisp_is_pair(args) ? (int)lisp_int(lisp_car(args))
                                 : splitScreenGetActivePane()->buffer_id;
  return lisp_make_bool(bufferClose(buffer_id) == 0);
}

/**
 * @brief Lisp function to create (or find, by name) a read-only scratch
 * buffer for programmatically-generated content
 * @details (editor-scratch-open name) — doesn't touch panes or the
 * active buffer at all; just returns the buffer's id so the caller can
 * fill it via editor-scratch-set-lines and/or place it in a pane
 * however it wants (see editor-explorer-sidebar-open). Calling this
 * again with the same name reuses the existing buffer (same dedup
 * bufferCreate() already does by filename).
 * @param args Lisp list of 1 argument: (name)
 * @return Lisp int: the buffer's id
 */
Lisp editorScratchOpen(const Lisp args, LispError *e, LispContext ctx) {
  const char *name = lisp_string(lisp_car(args));
  Utf8Char *uname = stringToUtf8((unsigned char *)name);
  const int id = bufferCreate(uname, READ_ONLY, EXPLORER_BUFF);
  gfree(uname);
  return lisp_make_int(id);
}

/**
 * @brief Lisp function to replace a scratch buffer's entire content
 * @details (editor-scratch-set-lines buffer-id lines) — lines is a list
 * of strings, one per row. Only affects EXPLORER_BUFF buffers (silently
 * does nothing otherwise, so a stale/wrong id can't corrupt a real file
 * buffer's content).
 * @param args Lisp list of 2 arguments: (buffer-id lines)
 * @return lisp_null()
 */
Lisp editorScratchSetLines(Lisp args, LispError *e, LispContext ctx) {
  const int buffer_id = (int)lisp_int(lisp_car(args));
  Lisp lines;
  struct buffer_t *buf;
  int i;
  const char *line_str;
  Utf8Char *uline;
  int len;
  Utf8Char *expanded;
  int expanded_len;
  args = lisp_cdr(args);
  lines = lisp_car(args);

  buf = bufferFindById(buffer_id);
  if (!buf || buf->type != EXPLORER_BUFF)
    return lisp_null();

  for (i = 0; i < buf->numrows; i++) {
    gfree(buf->row[i].characters);
    gfree(buf->row[i].attrs);
  }
  gfree(buf->row);
  buf->row = NULL;
  buf->numrows = 0;
  buf->x = 0;
  buf->y = 0;

  while (lisp_is_pair(lines)) {
    line_str = lisp_string(lisp_car(lines));
    uline = stringToUtf8((unsigned char *)line_str);
    len = utf8StringLen(uline) - 1; // utf8StringLen() counts the terminator too
    // Same tab expansion a file gets when it's loaded (a diff or grep hit
    // of tab-indented code used to reach the terminal as raw tabs).
    expanded = expandTabsForLine(uline, len, &expanded_len);
    if (expanded) {
      bufferInsertRow(buf, buf->numrows, expanded, expanded_len);
      gfree(expanded);
    } else {
      bufferInsertRow(buf, buf->numrows, uline, len);
    }
    gfree(uline);
    lines = lisp_cdr(lines);
  }
  buf->dirty = 0;

  return lisp_null();
}

/**
 * @brief Lisp function to open the file-explorer sidebar
 * @details (editor-explorer-sidebar-open name width) — creates/reuses a
 * scratch buffer called `name`, splits the screen with it as a
 * fixed-width left pane and whatever was in the active pane as the
 * right pane, and focuses the sidebar (switching to the "explorer"
 * prefix — see splitScreenWithSidebar()). The explorer package fills
 * the sidebar's content afterward via editor-scratch-set-lines.
 * @param args Lisp list of 2 arguments: (name width)
 * @return Lisp int: the sidebar buffer's id
 */
Lisp editorExplorerSidebarOpen(Lisp args, LispError *e, LispContext ctx) {
  const char *name = lisp_string(lisp_car(args));
  int width;
  EditorPane *active;
  int main_id;
  Utf8Char *uname;
  int sidebar_id;
  args = lisp_cdr(args);
  width = (int)lisp_int(lisp_car(args));

  active = splitScreenGetActivePane();
  main_id = active->buffer_id;

  // bufferFindByFilename() only decides whether the *buffer* needs
  // creating (the sidebar's tree content survives a close, same as any
  // other scratch buffer, so reopening usually finds it already there) —
  // it says nothing about whether the *split* still exists. Closing the
  // sidebar collapses back to one fullscreen pane (splitScreenCloseSidebar
  // -> splitScreenUnify), so on reopen there's no second pane to switch
  // into: splitScreenWithSidebar() has to run every time, to actually
  // recreate the two-pane layout, not just on the buffer's first creation.
  // Skipping it (as this used to, in the reuse branch) left the explorer
  // buffer to bufferSwitch() into whatever single pane was active —
  // fullscreen, at that pane's stale geometry, with the previous frame's
  // gutter/content never cleared underneath it.
  uname = stringToUtf8((unsigned char *)name);
  sidebar_id = bufferFindByFilename(uname);
  if (sidebar_id == -1)
    sidebar_id = bufferCreate(uname, READ_ONLY, EXPLORER_BUFF);
  gfree(uname);

  if (sidebar_id == -1)
    return lisp_make_int(-1); // bufferCreate() itself failed

  splitScreenWithSidebar(sidebar_id, main_id, width);
  return lisp_make_int(sidebar_id);
}

/**
 * @brief Lisp function to close the file-explorer sidebar
 * @details (editor-explorer-close) — collapses back to fullscreen,
 * keeping whichever pane holds real content (see
 * splitScreenCloseSidebar()).
 * @param args Lisp arguments (unused)
 * @return lisp_null()
 */
Lisp editorExplorerClose(Lisp args, LispError *e, LispContext ctx) {
  splitScreenCloseSidebar();
  return lisp_null();
}

Lisp editorOpenTerminal(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  unsigned char temp_str_file[5] = "term";
  Utf8Char *filename;
  int bufId;
  appDebug("[EDITOR OPEN TERMINAL]\n");
  active = splitScreenGetActivePane();
  filename = stringToUtf8(temp_str_file);
  bufId = bufferFindByFilename(filename);
  gfree(filename);
  if (bufId == -1)
    active->buffer_id = bufferCreate(NULL, READ_AND_WRITE, TERMINAL_BUFF);
  else
    bufferSwitch(bufId);
  return lisp_null();
}

Lisp editorSwitchNextBuffer(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *current;
  appDebug("switch buffer\n");
  // buffer_id is a monotonically-increasing counter, not a dense 0..N-1
  // array index (especially once any buffer's been closed, leaving gaps),
  // so "(id + 1) % count" can land on an id that doesn't exist. Walk the
  // actual list instead.
  active = splitScreenGetActivePane();
  current = bufferFindById(active->buffer_id);
  if (current) {
    // Through bufferSwitch() rather than assigning buffer_id directly, so
    // this lands in the same keymap the buffer switcher popup would give:
    // a terminal or a scratch buffer with its own prefix needs that prefix
    // activated however you arrived at it.
    bufferSwitch(current->next->buffer_id);
  }

  return lisp_null();
}

Lisp editorSwitchPreviousBuffer(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *current;
  appDebug("switch buffer\n");
  // buffer_id is a monotonically-increasing counter, not a dense 0..N-1
  // array index (especially once any buffer's been closed, leaving gaps),
  // so "(id + 1) % count" can land on an id that doesn't exist. Walk the
  // actual list instead.
  active = splitScreenGetActivePane();
  current = bufferFindById(active->buffer_id);
  if (current) {
    // Through bufferSwitch() rather than assigning buffer_id directly, so
    // this lands in the same keymap the buffer switcher popup would give:
    // a terminal or a scratch buffer with its own prefix needs that prefix
    // activated however you arrived at it.
    bufferSwitch(current->prev->buffer_id);
  }

  return lisp_null();
}

/**
 * @brief Lisp function to open the CTRL-x b buffer switcher popup
 * @details Pops a list of every open buffer up in the middle of the
 * screen; ARROW-UP/DOWN (or CTRL-p/CTRL-n) move the highlight, ENTER
 * switches to it, ESCAPE cancels. Key handling and rendering happen in
 * buffer_switcher.c, hooked into editorProcessKeypress()/
 * editorRefreshScreen() while the popup is visible.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 */
Lisp editorSwitchBufferPopup(Lisp args, LispError *e, LispContext ctx) {
  bufferSwitcherOpen();
  return lisp_null();
}

Lisp editorSwitchNextPane(Lisp args, LispError *e, LispContext ctx) {
  splitScreenSwitchPane();
  return lisp_null();
}

Lisp editorUnifiedPanes(Lisp args, LispError *e, LispContext ctx) {
  if (E.layout.num_panes - 1) {
    splitScreenUnify();
  }
  return lisp_null();
}

/**
 * @brief (editor-close-pane) — closes the pane that has focus (CTRL-x 0).
 * @details Its neighbours grow over the space and focus moves to them; the
 * buffer it showed stays open (CTRL-x k kills a buffer). With one pane
 * there's nothing to close, and it says so.
 * @return #t if a pane was closed, #f otherwise.
 */
Lisp editorClosePane(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_bool(splitScreenCloseActive() == 0);
}

/**
 * @brief (editor-close-other-panes) — keeps only the pane that has focus
 * (CTRL-x 1).
 * @details editor-unify-panes (CTRL-x *) keeps the first real pane, not
 * necessarily the one you're in; this keeps yours, cursor and scroll
 * included.
 */
Lisp editorCloseOtherPanes(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  splitScreenKeepOnlyActive();
  return lisp_null();
}

/**
 * @brief Lisp function to open a generic modal list picker
 * @details (editor-list-popup title items on-select [on-cancel] [filterable?] [on-move])
 * — a primitive any Lisp package can use to show a selectable list
 * without writing its own C popup. `items` is a list of (label . value)
 * pairs where label is a string; `on-select` is called with the chosen
 * pair's cdr when the user presses ENTER, `on-cancel` (optional, pass
 * '() for none) with no arguments if they press ESC instead.
 *
 * `filterable?` (optional, defaults to #f) turns on live filtering: any
 * printed key and BACKSPACE edit a query shown in the title bar, and the
 * list narrows to labels containing it (case-insensitive substring) as
 * you type — see find-file (CTRL-P) for what that feels like from the
 * user's side, and list_popup.c's own doc comment for when this is (and
 * isn't) the right primitive to reach for. Omitting it, or every existing
 * 3- and 4-argument caller (outline, latex-insert-environment, ...),
 * keeps the old modal-arrows-only behavior exactly as it was.
 *
 * `on-move` (optional) is called with the highlighted pair's cdr when the
 * popup opens and each time the highlight moves: a live preview, as the
 * theme picker (CTRL-x c t) does.
 * @param args Lisp list of 3-6 arguments: (title items on-select [on-cancel]
 * [filterable?] [on-move])
 * @return lisp_null()
 */
Lisp editorListPopup(Lisp args, LispError *e, LispContext ctx) {
  const char *title = lisp_string(lisp_car(args));
  Lisp items;
  Lisp on_select;
  Lisp on_cancel;
  Lisp on_move;
  int filterable;
  args = lisp_cdr(args);
  items = lisp_car(args);
  args = lisp_cdr(args);
  on_select = lisp_car(args);
  args = lisp_cdr(args);
  on_cancel = lisp_is_pair(args) ? lisp_car(args) : lisp_null();
  if (lisp_is_pair(args))
    args = lisp_cdr(args);
  filterable = lisp_is_pair(args) && lisp_is_true(lisp_car(args));
  if (lisp_is_pair(args))
    args = lisp_cdr(args);
  on_move = lisp_is_pair(args) ? lisp_car(args) : lisp_null();

  listPopupOpen(title, items, on_select, on_cancel, filterable);
  if (!lisp_is_null(on_move))
    listPopupSetOnMove(on_move);
  return lisp_null();
}

/**
 * @brief Lisp function to open the fuzzy project-file picker
 * @details (find-file [dir]) — pops up a modal list of every file in the
 * project (git ls-files inside a repo, a pruned find(1) otherwise, rooted
 * at `dir`, or else the current project, or else the working directory),
 * narrows it as you type, and opens the highlighted file into the active
 * pane on ENTER (reusing an already-open buffer for that path rather than
 * stacking a duplicate). ESC cancels. See file_finder.c.
 * @param args Lisp list of 0 or 1 arguments: ([dir])
 * @return lisp_null()
 */
Lisp l_findFile(Lisp args, LispError *e, LispContext ctx) {
  (void)e;
  (void)ctx;
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_STRING &&
      lisp_string(lisp_car(args))[0] != '\0')
    fileFinderOpenAt(lisp_string(lisp_car(args)));
  else
    fileFinderOpen();
  return lisp_null();
}

/**
 * @brief Shows terminal buffer `id` in pane `pane`, or in a new pane split
 * off the active one when `pane` is -1 (in the active pane itself when
 * there's no room to split). Focuses it when `focus`, else gives the focus
 * and the key prefix back to the pane that had them.
 */
static void showTerminalPane(const int id, int pane, const int focus, const int saved_prefix) {
  ScreenLayout *layout = splitScreenGetLayout();
  const int was_active = layout->active_pane;
  struct prefix_t prefix;
  if (pane < 0 || pane >= layout->num_panes) {
    pane = splitScreenSplitActive(SPLIT_HORIZONTAL) == 0 ? splitScreenGetLayout()->active_pane
                                                         : was_active;
    layout = splitScreenGetLayout();
  }
  layout->panes[pane].buffer_id = id;
  layout->panes[pane].shown_buffer_id = -1;
  splitScreenSyncTerminalSizes();
  if (focus) {
    splitScreenFocusPane(pane);
    prefix = find_prefix("term");
    if (prefix.prefix_id != -1)
      E.prefix_state = prefix.prefix_id;
  } else {
    splitScreenFocusPane(was_active);
    E.prefix_state = saved_prefix;
  }
}

/**
 * @brief Lisp function: run a program in a terminal pane of its own
 * @details (terminal-run "name" command [cwd [focus]]) — `command` is a
 * string, run by the platform's shell (as shell-run does), or a list
 * ("program" "arg" ...), run directly. It runs on a pseudo-terminal, so
 * it can draw and read keys: a build with colours, a serial monitor, a
 * gdbserver. `cwd` (#f or absent: the project root) is where it starts.
 * A terminal of the same name is closed first (its program ended) and the
 * new one takes its pane; otherwise the active pane is split. With
 * `focus` #f the keys stay where they were; by default they go to the
 * terminal (ESC gives the editor's keys back). When the program exits,
 * the pane keeps its output and the "terminal-exited" hook is run with
 * (name exit-code), the code -1 if unknown — how a build can go on to
 * flash only when it succeeded.
 * @return the terminal's buffer id, or #f if it couldn't start
 */
Lisp l_terminalRun(Lisp args, LispError *e, LispContext ctx) {
  const char *name;
  const char *cwd = NULL;
  Lisp command;
  Lisp it;
  char **shell_argv = NULL;
  const char **argv = NULL;
  Utf8Char *uname;
  struct buffer_t *old;
  ScreenLayout *layout;
  int focus = 1;
  int saved_prefix = E.prefix_state;
  int pane = -1;
  int argc = 0;
  int id = -1;
  int i;
  (void)ctx;
  if (!lisp_is_pair(args) || !lisp_is_pair(lisp_cdr(args)) ||
      lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_TOO_FEW_ARGS;
    return lisp_null();
  }
  name = lisp_string(lisp_car(args));
  command = lisp_car(lisp_cdr(args));
  args = lisp_cdr(lisp_cdr(args));
  if (lisp_is_pair(args)) {
    if (lisp_type(lisp_car(args)) == LISP_STRING && lisp_string(lisp_car(args))[0])
      cwd = lisp_string(lisp_car(args));
    if (lisp_is_pair(lisp_cdr(args)))
      focus = lisp_is_true(lisp_car(lisp_cdr(args)));
  }
  if (!*name) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  if (lisp_type(command) == LISP_STRING) {
    shell_argv = os_shell_argv(lisp_string(command));
    argv = (const char **)shell_argv;
  } else {
    for (it = command; lisp_is_pair(it); it = lisp_cdr(it)) {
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
    argv = gcalloc((size_t)argc + 1, sizeof(*argv));
    i = 0;
    for (it = command; argv && lisp_is_pair(it); it = lisp_cdr(it))
      argv[i++] = lisp_string(lisp_car(it));
  }
  uname = stringToUtf8((unsigned char *)name);
  if (!argv || !uname)
    goto done;

  old = bufferFindById(bufferFindByFilename(uname));
  if (old) {
    if (old->type != TERMINAL_BUFF) {
      editorSetStatusMessage("terminal-run: %s is already a buffer that isn't a terminal", name);
      goto done;
    }
    layout = splitScreenGetLayout();
    for (i = 0; i < layout->num_panes; i++)
      if (layout->panes[i].buffer_id == old->buffer_id)
        pane = i; // the new run goes where the last one was shown
    ptySessionClose(old); // a live one would make bufferClose() ask
    bufferClose(old->buffer_id);
  }
  ptySessionSetNextProgram(argv, cwd, NULL);
  id = bufferCreate(uname, READ_AND_WRITE, TERMINAL_BUFF);
  ptySessionSetNextProgram(NULL, NULL, NULL);
  if (id >= 0 && bufferFindById(id))
    showTerminalPane(id, pane, focus, saved_prefix);
  else
    id = -1;

done:
  gfree(uname);
  if (shell_argv)
    os_free_argv(shell_argv);
  else
    gfree((void *)argv);
  if (id < 0) {
    E.prefix_state = saved_prefix;
    return lisp_false();
  }
  return lisp_make_int(id);
}

/**
 * @brief Lisp function: id of the buffer in the active pane
 * @details (current-buffer-id) — lets code that runs later (a process
 * callback, a hook) check whether its own buffer is still the one on
 * screen before moving the cursor in it.
 * @return Lisp int, or -1 with no buffer
 */
Lisp l_currentBufferId(Lisp args, LispError *e, LispContext ctx) {
  const EditorPane *active = splitScreenGetActivePane();
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_int(active ? active->buffer_id : -1);
}

/**
 * @brief Lisp function: give a scratch buffer its own keymap
 * @details (editor-scratch-set-prefix buffer-id "prefix") — the prefix is
 * activated whenever that buffer gets focus (switching to it, or moving
 * into its pane), and right away if it's already the active pane's
 * buffer. Without this a scratch buffer falls back to the "explorer"
 * prefix. Only affects scratch buffers, like editor-scratch-set-lines.
 * @return #t if set, #f if buffer-id isn't a scratch buffer
 */
Lisp l_editorScratchSetPrefix(Lisp args, LispError *e, LispContext ctx) {
  int buffer_id;
  const char *prefix_name;
  struct buffer_t *buf;
  struct prefix_t prefix;
  (void)ctx;

  if (!lisp_is_pair(args) || !lisp_is_pair(lisp_cdr(args)) ||
      lisp_type(lisp_car(lisp_cdr(args))) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  buffer_id = (int)lisp_int(lisp_car(args));
  prefix_name = lisp_string(lisp_car(lisp_cdr(args)));

  buf = bufferFindById(buffer_id);
  if (!buf || buf->type != EXPLORER_BUFF)
    return lisp_false();

  snprintf(buf->focus_prefix, sizeof(buf->focus_prefix), "%s", prefix_name);
  if (splitScreenGetActivePane()->buffer_id == buffer_id) {
    prefix = find_prefix(prefix_name);
    if (prefix.prefix_id != -1)
      E.prefix_state = prefix.prefix_id;
  }
  return lisp_true();
}

/**
 * @brief Defines this file's builtins in the Lisp environment.
 * @details Called by initBuiltins() (init.c); the name each builtin has in Lisp is the first argument.
 */
void builtinsBuffersRegisterBuiltins(void) {
  registerBuiltin("editor-save", l_editorSave);
  registerBuiltin("editor-open-file", editorOpenFile);
  registerBuiltin("editor-open-config", editorOpenConfig);
  registerBuiltin("editor-switch-next-buffer", editorSwitchNextBuffer);
  registerBuiltin("editor-switch-prev-buffer", editorSwitchPreviousBuffer);
  registerBuiltin("editor-split-screen-vertical", l_editorSplitScreenVertical);
  registerBuiltin("editor-split-screen-horizontal",
                  l_editorSplitScreenHorizontal);
  registerBuiltin("editor-switch-next-pane", editorSwitchNextPane);
  registerBuiltin("editor-unify-panes", editorUnifiedPanes);
  registerBuiltin("editor-close-pane", editorClosePane);
  registerBuiltin("editor-close-other-panes", editorCloseOtherPanes);
  registerBuiltin("editor-open-terminal", editorOpenTerminal);
  registerBuiltin("editor-switch-buffer-popup", editorSwitchBufferPopup);
  registerBuiltin("editor-list-popup", editorListPopup);
  registerBuiltin("editor-open-file-path", editorOpenFilePath);
  registerBuiltin("list-buffers", l_listBuffers);
  registerBuiltin("editor-switch-to-buffer", editorSwitchToBuffer);
  registerBuiltin("editor-kill-buffer", editorKillBuffer);
  registerBuiltin("editor-prompt", editorPromptLisp);
  registerBuiltin("editor-scratch-open", editorScratchOpen);
  registerBuiltin("editor-scratch-set-lines", editorScratchSetLines);
  registerBuiltin("editor-explorer-sidebar-open", editorExplorerSidebarOpen);
  registerBuiltin("editor-explorer-close", editorExplorerClose);
  registerBuiltin("find-file", l_findFile);
  registerBuiltin("terminal-run", l_terminalRun);
  registerBuiltin("current-buffer-id", l_currentBufferId);
  registerBuiltin("editor-scratch-set-prefix", l_editorScratchSetPrefix);
}
