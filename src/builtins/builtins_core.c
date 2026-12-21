/**
 * @file builtins_core.c
 * @brief Lisp builtins for the editor's own machinery
 * @details Key bindings and prefixes (map-key, add-prefix), hooks (add-hook and
 * runHooks), keyboard macros, quitting, status messages, redraws, loading a Lisp
 * file and running a command by name. Also the functions that empty the tables
 * those fill when the configuration is reloaded.
 */

#include "builtins/builtins.h"
#include "buffer/buffer.h"
#include "core/config_load.h"
#include "daemon/daemon.h"
#include "base/define.h"
#include "core/editor_op.h"
#include "base/galloc.h"
#include "core/input.h"
#include "lsp/lsp_install.h"
#include "core/macro.h"
#include "base/project_files.h"
#include "ui/split_screen.h"
#include "ui/which_key.h"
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
 * @brief Finds a prefix configuration by name
 * @details Searches the prefix array for a prefix matching the given name.
 * Returns the first prefix (default) if no match is found.
 * @param prefix_name Name of the prefix to search for (max 64 chars)
 * @return Matching prefix_t structure, or E.prefix[0] if not found
 * @note Updates global editor state E
 */
struct prefix_t find_prefix(const char *prefix_name) {
  int i = E.number_of_prefix + 1;
  while (i--) {
    if (!strcmp(prefix_name, E.prefix[i].prefix_name)) {
      return E.prefix[i];
    }
  }
  return E.prefix[0];
}

/**
 * @brief The 4th argument of map-key, as " ext1 ext2 " (NULL for none)
 * @details Accepts one extension string ("py") or a list of them
 * ('("c" "h")); a leading '.' is dropped.
 */
static char *keyBindExtensions(Lisp arg) {
  size_t cap = 2;
  size_t len;
  char *out;
  const char *ext;
  Lisp it;

  if (lisp_is_null(arg))
    return NULL;
  for (it = arg; lisp_is_pair(it); it = lisp_cdr(it))
    cap += strlen(lisp_string(lisp_car(it))) + 1;
  if (!lisp_is_pair(arg))
    cap += strlen(lisp_string(arg)) + 1;
  out = galloc(cap);
  if (!out)
    return NULL;
  strcpy(out, " ");
  for (it = arg; !lisp_is_null(it);) {
    ext = lisp_is_pair(it) ? lisp_string(lisp_car(it)) : lisp_string(it);
    if (*ext == '.')
      ext++;
    len = strlen(out);
    snprintf(out + len, cap - len, "%s ", ext);
    if (!lisp_is_pair(it))
      break;
    it = lisp_cdr(it);
  }
  return out;
}

static int sameExtensions(const char *a, const char *b) {
  if (!a || !b)
    return a == b;
  return strcmp(a, b) == 0;
}

/**
 * @brief Lisp function to bind a command to a key sequence
 * @details Registers a keybinding with an associated Lisp command and optional
 * prefix modifier. Dynamically extends the keybind array.
 * @param args Lisp list of 3 or 4 arguments:
 *        (key-sequence command prefix-name [extensions])
 *        - key_sequence (string): The key or key combination to bind
 *        - command (Lisp): The Lisp command/function to execute
 *        - prefix_name (string): Prefix modifier name
 *        - extensions (optional, string or list of strings): only bind the
 *          key in buffers whose file has one of these extensions, e.g.
 *          "py" or '("c" "h"). Such a binding wins over a global one there,
 *          so every language package can bind the same key (CTRL-d).
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Updates global editor state E (key_binds array)
 */
Lisp mapKey(Lisp args, LispError *e, const LispContext ctx) {
  char key_sequence[64];
  int i;
  void *memory_temp;
  Lisp func;
  const char *prefix_name;
  struct prefix_t prefix;
  char *extensions;
  size_t key_len;
  // "M-x", "OPTION-x" and "SHIFT-ALT-a" bind what keyToString() calls
  // "ALT-x" and "ALT-A".
  keyCanonicalName(lisp_string(lisp_car(args)), key_sequence, sizeof(key_sequence));
  args = lisp_cdr(args);
  // second argument
  func = lisp_car(args);
  // Third argument
  args = lisp_cdr(args);
  prefix_name = lisp_string(lisp_car(args));
  prefix = find_prefix(prefix_name);
  // Optional fourth argument
  args = lisp_cdr(args);
  extensions = lisp_is_null(args) ? NULL : keyBindExtensions(lisp_car(args));

  // Check if key already bind

  for (i = 0; i < E.number_of_keybinds; ++i) {
    if (strcmp(E.key_binds[i].key_sequence, key_sequence) == 0 &&
        E.key_binds[i].prefix_id == prefix.prefix_id &&
        sameExtensions(E.key_binds[i].extensions, extensions)) {
      // Keybind found: the new binding replaces it. (This used to
      // write the last binding in the table instead of this one, so
      // re-binding a key silently re-bound some other key.)
      E.key_binds[i].command = func;
      gfree(extensions);
      whichKeyInvalidate();
      return lisp_null();
    }
  }

  memory_temp =
      grealloc(E.key_binds, ++E.number_of_keybinds * sizeof(struct keyBind_t));
  E.key_binds = (struct keyBind_t *)memory_temp;
  if (!E.key_binds)
    editorQuit(args, e, ctx);
  key_len = strlen(key_sequence);
  E.key_binds[E.number_of_keybinds - 1].key_sequence = (char *)galloc(key_len + 1);
  memcpy(E.key_binds[E.number_of_keybinds - 1].key_sequence, key_sequence, key_len + 1);

  E.key_binds[E.number_of_keybinds - 1].command = func;
  E.key_binds[E.number_of_keybinds - 1].prefix_id = prefix.prefix_id;
  E.key_binds[E.number_of_keybinds - 1].extensions = extensions;

  // The which-key panel caches a resolved command name per binding; adding
  // one invalidates that mapping.
  whichKeyInvalidate();

  return lisp_null();
}

/**
 * @brief bFrees all dynamically allocated editor structures
 * @details Releases memory for prefix table, keybinds, filename, and all rows.
 * Called during shutdown to prevent memory leaks.
 * @note Updates global editor state E
 */
void keyBindsClear(void) {
  int i;
  for (i = 0; i < E.number_of_keybinds; ++i) {
    gfree(E.key_binds[i].key_sequence);
    gfree(E.key_binds[i].extensions);
  }
  gfree(E.key_binds);
  E.key_binds = NULL;
  E.number_of_keybinds = 0;
  gfree(E.hooks);
  E.hooks = NULL;
  E.number_of_hooks = 0;
  // which-key's caches are keyed off the tables freed just above.
  whichKeyInvalidate();
  whichKeyFreeCommandList();
}

void lspServersClear(void) {
  int i;
  int j;
  for (i = 0; i < E.number_of_lsp_servers; ++i)
    for (j = 0; j < LSP_SERVER_MAX_ARGS && E.lsp_servers[i].argv[j]; ++j)
      gfree(E.lsp_servers[i].argv[j]);
  gfree(E.lsp_servers);
  E.lsp_servers = NULL;
  E.number_of_lsp_servers = 0;
}

void languagesClear(void) {
  int i;
  for (i = 0; i < E.number_of_languages; i++)
    gfree(E.languages[i].words);
  gfree(E.languages);
  E.languages = NULL;
  E.number_of_languages = 0;
}

void bFree_structs(void) {
  int i, j;
  struct buffer_t *b;
  struct buffer_t *next;
  for (i = 0; i < E.number_of_keybinds; ++i) {
    gfree(E.key_binds[i].key_sequence);
    E.key_binds[i].key_sequence = NULL;
    gfree(E.key_binds[i].extensions);
    E.key_binds[i].extensions = NULL;
  }
  gfree(E.key_binds);
  E.key_binds = NULL;
  E.number_of_keybinds = 0;

  gfree(E.hooks);
  E.hooks = NULL;
  E.number_of_hooks = 0;

  // which-key's caches are keyed off the tables freed just above.
  whichKeyInvalidate();
  whichKeyFreeCommandList();

  // Buffers are a circular doubly-linked list now, each node individually
  // allocated — capture `next` before freeing `b` (a do-while keyed off
  // b->buffer_id would dereference already-freed memory once the loop
  // wraps back around), and use the known count rather than an ID check
  // to know when to stop.
  if (E.buffers != NULL) {
    b = E.buffers;
    for (i = 0; i < E.number_of_buffer; ++i) {
      next = b->next;
      bufferFree(b);
      b = next;
    }
  }
  E.buffers = NULL;
  E.number_of_buffer = 0;

  // (lsp-server ...) registrations: the table, and each argv string
  // (utilStrdup — plain malloc, which gfree hands back to gfree()).
  for (i = 0; i < E.number_of_lsp_servers; ++i)
    for (j = 0; j < LSP_SERVER_MAX_ARGS && E.lsp_servers[i].argv[j]; ++j)
      gfree(E.lsp_servers[i].argv[j]);
  gfree(E.lsp_servers);
  E.lsp_servers = NULL;
  E.number_of_lsp_servers = 0;
  lspInstallFree(); // (lsp-server-install ...) registrations

  editorFreeScreenCache();
}

/**
 * @brief Lisp function to quit the editor
 * @details Closes editor with unsaved changes protection. Prompts user to
 * confirm quit after multiple attempts if file is dirty. Only requests the
 * exit here — actual teardown (deInitEditor/bFree_structs) happens in
 * main() after editorRunLoop() returns, never from inside this function.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Updates quit_times_buffer counter
 * @see main()
 */
Lisp editorQuit(Lisp args, LispError *e, LispContext ctx) {
  // In the daemon this closes the window it was typed in, and the buffers
  // stay open in the daemon: nothing unsaved is lost, so no warning.
  if (daemonIsRunning()) {
    // Except for a file a program waits on (narval -w): its unsaved changes
    // go with the window, and that program reads the file as it is.
    if (daemonWindowWaitUnsaved() && E.quit_times_buffer > 0) {
      editorSetStatusMessage("WARNING! Someone waits for a file with unsaved changes. Quit again "
                             "to leave them out, or save first.");
      --E.quit_times_buffer;
      return lisp_null();
    }
    E.exit_requested = 1;
    return lisp_null();
  }
  if (E.dirty && E.quit_times_buffer > 0) {
    editorSetStatusMessage("WARNING! Changes hasn't been saved. Press Ctrl-Q "
                           "another time to quit.");
    --E.quit_times_buffer;
    return lisp_null();
  }

  // deInitEditor() tears down the Lisp context itself (lisp_shutdown).
  // Calling it here, synchronously, would free the interpreter's heap
  // while this very function is still executing *inside* a live
  // lisp_apply/eval_r call chain — a use-after-free the moment that
  // machinery tries to unwind. Just request the exit; editorRunLoop()
  // checks exit_requested and returns cleanly, and main() does teardown
  // only once no Lisp evaluation is on the stack anymore.
  //
  // Terminal teardown deliberately isn't done here either: this runs
  // mid-iteration, and the rest of that iteration still calls
  // editorRefreshScreen(), which repainted the whole UI right back over
  // the cleared screen. editorRunLoop() restores the terminal once, after
  // the loop has actually stopped drawing.
  E.exit_requested = 1;
  return lisp_null();
}

/**
 * @brief (editor-abort) — quits, unsaved changes and all, with exit status 1.
 * @details For when narval is somebody's $EDITOR (`narval -w`): `git commit`
 * and the like read a failing editor as "don't go on". In a daemon it closes
 * this window only, the way editor-quit does, and the waiting program gets
 * the failure. Nothing asks first.
 */
Lisp editorAbort(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  E.exit_status = 1;
  E.exit_requested = 1;
  return lisp_null();
}

/**
 * @brief (editor-load-file path) — evaluates every form in a Lisp file, as
 * the config is loaded: a failing form is reported and the rest still run.
 * Returns #t when the file was read and every form ran.
 */
Lisp editorLoadFile(Lisp args, LispError *e, LispContext ctx) {
  (void)e;
  (void)ctx;
  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING)
    return lisp_false();
  return lisp_make_bool(configLoadFile(lisp_string(lisp_car(args)), lisp_string(lisp_car(args)),
                                       NULL) == 0);
}

/**
 * @brief Lisp function: M-x style "execute command"
 * @details Prompts for a command name, looks it up as a symbol in the
 * global Lisp environment, and calls it with no arguments if it's bound
 * to a callable value — a builtin (registerBuiltin) or a user-defined
 * function (define/lambda), the same environment map-key resolves
 * against. Bound to ALT-x in the default config.
 * @param args Lisp arguments (unused)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 */
Lisp editorExecuteCommand(Lisp args, LispError *e, const LispContext ctx) {
  Utf8Char *name;
  char *name_str;
  char *picked;
  int present;
  Lisp sym;
  Lisp val;
  LispError call_error;
  // Snapshot the callable names once, here, rather than per-frame inside the
  // help panel: building it walks the global env into an alist, which
  // allocates Lisp memory, and the panel redraws on every keystroke.
  whichKeyBuildCommandList();
  E.prompt_is_command = 1;
  E.prompt_command_selected = 0;
  name = editorPrompt("M-x: %u", NULL, 0);
  E.prompt_is_command = 0;
  if (!name) {
    whichKeyFreeCommandList();
    return lisp_null();
  }

  // What's typed needn't be a whole name: ENTER runs the match the panel
  // highlights ("sv" runs editor-save), the name itself when it is one.
  name_str = (char *)utf8ToString(name);
  gfree(name);
  picked = whichKeyCommandPick(name_str);
  whichKeyFreeCommandList();
  if (picked) {
    gfree(name_str);
    name_str = picked;
  }

  present = 0;
  sym = lisp_make_symbol(name_str, ctx);
  // lisp_env(ctx) fetches the *current* global env fresh — the interpreter's
  // GC is a moving/compacting collector that relocates the whole heap and
  // updates ctx.p->env internally on every collection, but never touches any
  // copy of that Lisp value a caller cached earlier. A cached copy (E.env
  // used to be exactly that) goes stale the moment a single collection runs
  // — which happens once, unconditionally, at the end of lisp_lib_load(),
  // before this function is ever even reachable.
  val = lisp_env_lookup(lisp_env(ctx), sym, &present);

  if (!present) {
    editorSetStatusMessage("No such command: %s", name_str);
    gfree(name_str);
    return lisp_null();
  }

  if (lisp_type(val) != LISP_FUNC && lisp_type(val) != LISP_LAMBDA) {
    editorSetStatusMessage("Not a command: %s", name_str);
    gfree(name_str);
    return lisp_null();
  }

  call_error = LISP_ERROR_NONE;
  lisp_apply(val, lisp_null(), &call_error, ctx);
  if (call_error != LISP_ERROR_NONE)
    editorSetStatusMessage("Error running: %s", name_str);

  gfree(name_str);
  return lisp_null();
}

/**
 * @brief Lisp function to read the character under the cursor
 * @details (editor-read-char) — returns the character at the active
 * buffer's cursor position. Returns #f when there is nothing there: the
 * cursor sits at (or past) the end of the line, the row is out of range,
 * or there's no buffer. Callers test for that with a plain (if ch ...).
 *
 * A char in this dialect is one byte, so for a multi-byte UTF-8 cell this
 * hands back the lead byte — which is >= 0x80 and so reads as "not a word
 * character" to the ASCII-range predicates in init.lisp. That's the
 * intended behaviour for word motion; it is not a general text accessor.
 * @param args Lisp arguments (unused)
 * @return Lisp character, or #f
 */
Lisp editorReadChar_L(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active;
  struct buffer_t *buffer;
  Row *row;
  (void)args;
  (void)e;
  (void)ctx;
  active = splitScreenGetActivePane();
  buffer = bufferFindById(active->buffer_id);
  if (!buffer || buffer->y < 0 || buffer->y >= buffer->numrows)
    return lisp_make_bool(0);

  row = &buffer->row[buffer->y];
  if (buffer->x < 0 || buffer->x >= row->size)
    return lisp_make_bool(0);

  return lisp_make_char(row->characters[buffer->x].character[0]);
}

/**
 * @brief Lisp function to set the current prefix mode
 * @details Changes the editor's prefix state to a named prefix, affecting which
 * keybindings are active. Updates status message to show active prefix.
 * @param args Lisp list with one argument: prefix name (string)
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Updates global editor state E (prefix_state)
 * @see find_prefix()
 */
Lisp editorSetPrefix(const Lisp args, LispError *e, LispContext ctx) {
  /*
   * Set the prefix state of editor to the prefix in argument
   */
  const char *prefix_name = lisp_string(lisp_car(args));
  struct prefix_t prefix = find_prefix(prefix_name);
  E.prefix_state = prefix.prefix_id;
  // Not logged: every CTRL-x would add two lines to *debug-log*.
  editorShowStatus("prefix %s", prefix.prefix_name);
  appTrace("prefix %s set", prefix_name);

  return lisp_null();
}

/**
 * @brief Lisp function to define a new prefix modifier
 * @details Registers a named prefix modifier that can be used with keybindings
 * to create context-aware command sequences (e.g., Ctrl-X as a prefix).
 * (add-prefix "name" [sticky?]) — sticky? defaults to #f (matching every
 * existing prefix's behavior: one keystroke under it runs, then
 * executeKeyBind() auto-resets to "no-prefix" unless the command itself
 * changed the prefix). Pass #t for a prefix meant to stay active across
 * multiple keystrokes instead, e.g. arrow-key navigation in a sidebar.
 * @param args Lisp list of 1 or 2 arguments: (name [sticky?])
 * @param e Error pointer for Lisp error handling
 * @param ctx Lisp context
 * @return lisp_null()
 * @note Updates global editor state E (prefix array)
 */
Lisp editorPrefix(Lisp args, LispError *e, LispContext ctx) {
  const char *name = lisp_string(lisp_car(args));
  struct prefix_t *grown;
  struct prefix_t *p;
  int i;
  int has_sticky;
  int sticky;

  args = lisp_cdr(args);
  has_sticky = lisp_is_pair(args);
  sticky = has_sticky && lisp_bool(lisp_car(args));

  // Declaring a prefix again (a package and the personal config both
  // calling (add-prefix "user")) keeps the one already there: a second
  // entry with a new id would win find_prefix(), and every key bound under
  // the first one would stop working.
  for (i = 0; i <= E.number_of_prefix; ++i) {
    if (strcmp(E.prefix[i].prefix_name, name) == 0) {
      if (has_sticky)
        E.prefix[i].sticky = sticky;
      return lisp_null();
    }
  }

  grown = (struct prefix_t *)grealloc(
      E.prefix, (E.number_of_prefix + 2) * sizeof(struct prefix_t));
  if (!grown)
    return lisp_null();
  E.prefix = grown;
  p = &E.prefix[++E.number_of_prefix];
  memset(p, 0, sizeof(*p));
  p->prefix_id = E.number_of_prefix;
  // strncpy() doesn't terminate a name of 64 bytes or more.
  strncpy(p->prefix_name, name, sizeof(p->prefix_name) - 1);
  p->sticky = sticky;
  return lisp_null();
}

// ─── Hooks ──────────────────────────────────────────────────────────────────

/**
 * @brief Lisp function to register a callback for a named editor event
 * @details (add-hook "event-name" fn) — fn must be a callable value (a
 * lambda or a symbol bound to one), not the '(quoted-list) convention
 * map-key uses. Multiple hooks may share an event name; they all run, in
 * registration order, when runHooks() fires that event.
 * @param args Lisp list of 2 arguments: (event-name fn)
 * @return lisp_null()
 * @note Updates global editor state E (hooks array)
 */
Lisp addHook(Lisp args, LispError *e, LispContext ctx) {
  const char *event_name = lisp_string(lisp_car(args));
  Lisp callback;
  void *mem;
  args = lisp_cdr(args);
  callback = lisp_car(args);

  mem = grealloc(E.hooks, (E.number_of_hooks + 1) * sizeof(struct hookBind_t));
  if (!mem)
    return lisp_null();
  E.hooks = (struct hookBind_t *)mem;

  strncpy(E.hooks[E.number_of_hooks].event_name, event_name, 63);
  E.hooks[E.number_of_hooks].event_name[63] = '\0';
  E.hooks[E.number_of_hooks].callback = callback;
  E.number_of_hooks++;

  return lisp_null();
}

/**
 * @brief Runs every hook registered for event_name, passing it args
 * @details Called from C at specific editor lifecycle points (see
 * builtins.h for the current list of events and their argument lists).
 * Errors inside a hook are logged via appDebug and otherwise swallowed —
 * one misbehaving hook must not be able to take the editor down, matching
 * the fire-and-forget error handling already used for keybindings.
 * @param event_name Event identifier, matched verbatim against add-hook calls
 * @param args Already-evaluated Lisp list of arguments passed to each callback
 */
void runHooks(const char *event_name, const Lisp args) {
  int i;
  LispError hook_error;
  for (i = 0; i < E.number_of_hooks; i++) {
    if (strcmp(E.hooks[i].event_name, event_name) != 0)
      continue;
    hook_error = LISP_ERROR_NONE;
    lisp_apply(E.hooks[i].callback, args, &hook_error, E.ctx);
    if (hook_error != LISP_ERROR_NONE)
      logError("[hook] a \"%s\" hook raised an error", event_name);
  }
}

/**
 * @brief Lisp function: show a message on the status line
 * @details (editor-message "text") — the same line hover results and
 * "File saved" use; it fades like any other status message.
 * @return lisp_null()
 */
Lisp l_editorMessage(Lisp args, LispError *e, LispContext ctx) {
  (void)ctx;
  if (!lisp_is_pair(args) || lisp_type(lisp_car(args)) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  editorSetStatusMessage("%s", lisp_string(lisp_car(args)));
  return lisp_null();
}

/**
 * @brief Lisp function: (editor-redisplay) — draw the screen now, from
 * inside a long-running command, so a message set just before it shows.
 * @details While init.lisp is still loading there are no buffers to draw
 * yet: only the message line is drawn (the package manager's "Installing
 * …" at startup). In batch mode (narval --sync-packages) messages go to
 * stdout as they're set, and this does nothing.
 */
Lisp l_editorRedisplay(Lisp args, LispError *e, LispContext ctx) {
  struct abuf ab = ABUF_INIT;
  (void)args;
  (void)e;
  (void)ctx;
  if (E.batch)
    return lisp_null();
  if (E.initialized) {
    editorRefreshScreen();
    return lisp_null();
  }
  editorDrawMessageBar(&ab);
  screenWrite(ab.b, (size_t)ab.len);
  abFree(&ab);
  return lisp_null();
}

/**
 * @brief Lisp function: (editor-initialized?) — #f while init.lisp (and
 * every package it loads) is being evaluated, #t from then on.
 */
Lisp l_editorInitialized(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_bool(E.initialized);
}

/**
 * @brief Lisp function: (editor-batch?) — #t when narval runs without a
 * screen (narval --sync-packages): nothing can be asked, and background
 * processes would never report back.
 */
Lisp l_editorBatch(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  return lisp_make_bool(E.batch);
}

/**
 * @brief Lisp function to start recording a keyboard macro.
 * @return lisp_null()
 * @see macroStartRecording()
 */
Lisp macroStart(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  macroStartRecording();
  return lisp_null();
}

/**
 * @brief Lisp function to stop recording the keyboard macro.
 * @return lisp_null()
 * @see macroStopRecording()
 */
Lisp macroEnd(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  macroStopRecording();
  return lisp_null();
}

/**
 * @brief Lisp function to replay the last keyboard macro, (macro-run) once
 * or (macro-run n) n times.
 * @return lisp_null()
 * @see macroRun()
 */
Lisp macroRunBuiltin(Lisp args, LispError *e, LispContext ctx) {
  int times;
  (void)e;
  (void)ctx;
  times = 1;
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_INT)
    times = (int)lisp_int(lisp_car(args));
  macroRun(times);
  return lisp_null();
}

/**
 * @brief Lisp function to repaint the whole screen on the next frame, for
 * when something else drew over it.
 * @return lisp_null()
 * @see editorFreeScreenCache()
 */
Lisp editorRedraw(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  // Dropping both caches makes the next frame go out in full.
  editorFreeScreenCache();
  return lisp_null();
}

/**
 * @brief Defines this file's builtins in the Lisp environment.
 * @details Called by initBuiltins() (init.c); the name each builtin has in Lisp is the first argument.
 */
void builtinsCoreRegisterBuiltins(void) {
  registerBuiltin("map-key", mapKey);
  registerBuiltin("editor-quit", editorQuit);
  registerBuiltin("editor-abort", editorAbort);
  registerBuiltin("editor-load-file", editorLoadFile);
  registerBuiltin("editor-redisplay", l_editorRedisplay);
  registerBuiltin("editor-initialized?", l_editorInitialized);
  registerBuiltin("editor-batch?", l_editorBatch);
  registerBuiltin("editor-read-char", editorReadChar_L);
  registerBuiltin("add-prefix", editorPrefix);
  registerBuiltin("editor-set-prefix", editorSetPrefix);
  registerBuiltin("macro-start", macroStart);
  registerBuiltin("macro-end", macroEnd);
  registerBuiltin("macro-run", macroRunBuiltin);
  registerBuiltin("editor-redraw", editorRedraw);
  registerBuiltin("add-hook", addHook);
  registerBuiltin("execute-command", editorExecuteCommand);
  registerBuiltin("editor-message", l_editorMessage);
}
