/**
 * @file builtins_lsp.c
 * @brief Lisp builtins for the language-server client
 * @details Registering servers, go to definition and references, symbols, hover,
 * signature help, rename, code actions, formatting, and the state of the running
 * clients. The client itself is lsp_client.c and its siblings (lsp_internal.h).
 */

#include "builtins/builtins.h"
#include "buffer/buffer.h"
#include "lsp/completion.h"
#include "core/editor_op.h"
#include "base/galloc.h"
#include "core/input.h"
#include "base/project_files.h"
#include "project/jumplist.h"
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

Lisp editorAutoComplete(Lisp args, LispError *e, LispContext ctx) {
  LspClient *lsp = lspActiveClient();
  EditorPane *active;
  struct buffer_t *buffer;
  if (!E.constantes.LSP) {
    return lisp_null();
  }
  appDebug("editor-auto-complete\n");
  active = splitScreenGetActivePane();
  buffer = bufferFindById(active->buffer_id);
  lspRequestCompletion(lsp, buffer, buffer->y, buffer->x,
                       active->cursor_x + active->origin_x +
                           editorGutterWidth(buffer),
                       active->cursor_y + active->origin_y);
  return lisp_null();
}

/**
 * @brief Lisp function to register a language server for a file extension
 * @details (lsp-server "ext" "language-id" "command" "arg1" "arg2" ...)
 * e.g. (lsp-server "c" "c" "clangd") or
 * (lsp-server "py" "python" "pyright-langserver" "--stdio"). The server is
 * only ever actually spawned for the first matching file opened in a
 * session (see bufferMaybeStartLsp) — registering it here just tells
 * narval what to run and what LSP languageId to announce.
 * @param args Lisp list: (extension language-id command args...)
 * @return lisp_null()
 * @note Updates global editor state E (lsp_servers array)
 */
Lisp lspRegisterServer(Lisp args, LispError *e, LispContext ctx) {
  const char *ext = lisp_string(lisp_car(args));
  const char *lang_id;
  const char *command;
  void *mem;
  struct lspServerConfig_t *cfg;
  int argc;
  int i;
  args = lisp_cdr(args);
  lang_id = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  command = lisp_is_null(args) ? "" : lisp_string(lisp_car(args));

  // The first server registered for an extension is the one used. Two
  // packages claiming the same extension (nodejs and angular both take
  // "ts") used to fail silently: say which one won.
  for (i = 0; i < E.number_of_lsp_servers; i++) {
    cfg = &E.lsp_servers[i];
    if (strcmp(cfg->extension, ext) != 0)
      continue;
    if (cfg->argv[0] && strcmp(cfg->argv[0], command) != 0) {
      editorSetStatusMessage("lsp-server: .%s already uses %s, ignoring %s "
                             "(two packages claim .%s)",
                             ext, cfg->argv[0], command, ext);
      logWarn("[lsp] lsp-server: .%s already registered with %s; ignoring %s",
               ext, cfg->argv[0], command);
    }
    return lisp_null();
  }

  mem = grealloc(E.lsp_servers, (E.number_of_lsp_servers + 1) *
                                    sizeof(struct lspServerConfig_t));
  if (!mem)
    return lisp_null();
  E.lsp_servers = (struct lspServerConfig_t *)mem;

  cfg = &E.lsp_servers[E.number_of_lsp_servers];
  memset(cfg, 0, sizeof(*cfg));
  strncpy(cfg->extension, ext, sizeof(cfg->extension) - 1);
  strncpy(cfg->language_id, lang_id, sizeof(cfg->language_id) - 1);

  argc = 0;
  while (!lisp_is_null(args) && argc < LSP_SERVER_MAX_ARGS) {
    cfg->argv[argc] = utilStrdup(lisp_string(lisp_car(args)));
    argc++;
    args = lisp_cdr(args);
  }
  cfg->argv[argc] = NULL;

  E.number_of_lsp_servers++;
  return lisp_null();
}

/**
 * @brief Lisp function to jump to the definition of the symbol at the
 * cursor. Async: the actual jump happens once the server responds — see
 * lsp_on_definition_response() in lsp_requests.c.
 * @return lisp_null()
 */
Lisp lspDefinition(Lisp args, LispError *e, LispContext ctx) {
  LspClient *lsp = lspActiveClient();
  EditorPane *active;
  struct buffer_t *buf;
  (void)args;
  (void)e;
  (void)ctx;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY)
    return lisp_null();

  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf)
    return lisp_null();

  lspRequestDefinition(lsp, buf, buf->y, buf->x);
  return lisp_null();
}

/**
 * @brief Lisp function to list the references to the symbol at the cursor
 * @details (lsp-references) — asks the server (async); the answer is shown
 * in the "*search*" buffer, grouped by file, ENTER jumps to one.
 * @return lisp_null()
 */
Lisp lspReferences(Lisp args, LispError *e, LispContext ctx) {
  LspClient *lsp = lspActiveClient();
  EditorPane *active;
  struct buffer_t *buf;
  (void)args;
  (void)e;
  (void)ctx;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY) {
    editorSetStatusMessage("LSP not ready");
    return lisp_null();
  }

  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf)
    return lisp_null();

  jumpPush(); // the list opens in *search*: CTRL-o comes back to here
  lspRequestReferences(lsp, buf, buf->y, buf->x);
  return lisp_null();
}

/**
 * @brief Lisp function to list the symbols of the current buffer
 * @details (lsp-document-symbols) — asks the server (blocking up to 2s)
 * and returns one (label . row) pair per symbol, in file order, a struct's
 * fields indented under it: the shape (editor-list-popup ...) takes, so
 * the outline package can show them as they are. '() when there's no
 * server for this buffer or it didn't answer, so callers can fall back.
 * @return The list, or lisp_null()
 */
Lisp lspDocumentSymbols(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = active ? bufferFindById(active->buffer_id) : NULL;
  LspClient *lsp = buf ? lspClientForBuffer(buf) : NULL;
  LspSymbol *symbols;
  Lisp head;
  Lisp tail;
  Lisp cell;
  char label[512];
  int n;
  int i;
  (void)args;
  (void)e;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY ||
      buf->type != FILE_BUFF)
    return lisp_null();

  n = lspRequestDocumentSymbols(lsp, buf, &symbols);
  head = lisp_null();
  tail = lisp_null();
  for (i = 0; i < n; i++) {
    snprintf(label, sizeof(label), "%d: %*s%s %s", symbols[i].line + 1,
             symbols[i].depth * 2, "", lspSymbolKindName(symbols[i].kind),
             symbols[i].name);
    cell = lisp_cons(lisp_cons(lisp_make_string2(label, ctx),
                               lisp_make_int(symbols[i].line), ctx),
                     lisp_null(), ctx);
    if (lisp_is_null(head))
      head = cell;
    else
      lisp_set_cdr(tail, cell);
    tail = cell;
  }
  if (n > 0)
    lspFreeSymbols(symbols, n);
  return head;
}

/**
 * @brief Lisp function to search the project's symbols by name
 * @details (lsp-workspace-symbols [query]) — prompts for the name when no
 * query is given, then asks the server (async); the matches are listed in
 * the "*search*" buffer, ENTER jumps to one.
 * @return lisp_null()
 */
Lisp lspWorkspaceSymbols(Lisp args, LispError *e, LispContext ctx) {
  LspClient *lsp = lspActiveClient();
  Utf8Char *input;
  char *query;
  (void)e;
  (void)ctx;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY) {
    editorSetStatusMessage("LSP not ready");
    return lisp_null();
  }

  jumpPush(); // the list opens in *search*: CTRL-o comes back to here
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_STRING) {
    lspRequestWorkspaceSymbols(lsp, lisp_string(lisp_car(args)));
    return lisp_null();
  }

  input = editorPrompt("Symbol: %s (ESC to cancel)", NULL, 0);
  if (!input)
    return lisp_null();
  query = (char *)utf8ToString(input);
  gfree(input);
  if (query && query[0] != '\0')
    lspRequestWorkspaceSymbols(lsp, query);
  gfree(query);
  return lisp_null();
}

/**
 * @brief Lisp function to show what the macro under the cursor expands to
 * @details (lsp-expand-macro) — its definition and expansion in the hover
 * popup. Waits for the server (up to 1.5s).
 * @return lisp_null()
 */
Lisp lspExpandMacro(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = active ? bufferFindById(active->buffer_id) : NULL;
  LspClient *lsp = buf ? lspClientForBuffer(buf) : NULL;
  (void)args;
  (void)e;
  (void)ctx;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY) {
    editorSetStatusMessage("LSP not ready");
    return lisp_null();
  }
  lspShowMacroExpansion(lsp, buf);
  return lisp_null();
}

/**
 * @brief Lisp function to show or hide the memory layout of a struct
 * @details (lsp-struct-layout) — after each field of the struct around the
 * cursor, its offset, size and the padding after it; after the struct's
 * name, its size and total padding. Again (or an edit) hides them.
 * @return lisp_null()
 */
Lisp lspStructLayout(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = active ? bufferFindById(active->buffer_id) : NULL;
  LspClient *lsp = buf ? lspClientForBuffer(buf) : NULL;
  (void)args;
  (void)e;
  (void)ctx;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY) {
    editorSetStatusMessage("LSP not ready");
    return lisp_null();
  }
  lspToggleStructLayout(lsp, buf);
  return lisp_null();
}

/**
 * @brief Lisp function to list who calls the function at the cursor
 * @details (lsp-incoming-calls [depth]) — the function, then its callers
 * indented under it, theirs under them, `depth` levels (default 3, at
 * most 5): a list of (label . (path row col)) pairs, (path row col) being
 * where the call is — the shape (editor-list-popup ...) and
 * (lsp-goto-location ...) take. '() when there's nothing to show.
 * @return The list, or lisp_null()
 */
Lisp lspIncomingCalls(Lisp args, LispError *e, LispContext ctx) {
  EditorPane *active = splitScreenGetActivePane();
  struct buffer_t *buf = active ? bufferFindById(active->buffer_id) : NULL;
  LspClient *lsp = buf ? lspClientForBuffer(buf) : NULL;
  LspCallNode *nodes;
  Lisp head;
  Lisp tail;
  Lisp cell;
  Lisp loc;
  int depth = 3;
  int n;
  int i;
  (void)e;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY)
    return lisp_null();
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_INT)
    depth = (int)lisp_int(lisp_car(args));

  n = lspIncomingCallTree(lsp, buf, depth, &nodes);
  head = lisp_null();
  tail = lisp_null();
  for (i = 0; i < n; i++) {
    loc = lisp_cons(lisp_make_string2(nodes[i].path, ctx),
                    lisp_cons(lisp_make_int(nodes[i].line),
                              lisp_cons(lisp_make_int(nodes[i].col), lisp_null(), ctx),
                              ctx),
                    ctx);
    cell = lisp_cons(lisp_cons(lisp_make_string2(nodes[i].label, ctx), loc, ctx),
                     lisp_null(), ctx);
    if (lisp_is_null(head))
      head = cell;
    else
      lisp_set_cdr(tail, cell);
    tail = cell;
  }
  if (n > 0)
    lspFreeCallTree(nodes, n);
  return head;
}

/**
 * @brief Lisp function to open a file at a position
 * @details (lsp-goto-location (path row col)) — switches to the file's
 * buffer (opening it if needed) with the cursor at 0-based row/col: what
 * an item of (lsp-incoming-calls) carries.
 * @return lisp_null()
 */
Lisp lspGotoLocationBuiltin(Lisp args, LispError *e, LispContext ctx) {
  Lisp loc = lisp_car(args);
  (void)e;
  (void)ctx;
  if (!lisp_is_pair(loc) || lisp_type(lisp_car(loc)) != LISP_STRING ||
      !lisp_is_pair(lisp_cdr(loc)) || !lisp_is_pair(lisp_cdr(lisp_cdr(loc))))
    return lisp_null();
  lspGotoLocation(lisp_string(lisp_car(loc)), (int)lisp_int(lisp_car(lisp_cdr(loc))),
                  (int)lisp_int(lisp_car(lisp_cdr(lisp_cdr(loc)))));
  return lisp_null();
}

/**
 * @brief Lisp function to list every diagnostic of the open buffers
 * @details (lsp-diagnostics) — in the "*search*" buffer, ENTER jumps to one.
 * @return lisp_null()
 */
Lisp lspDiagnostics(Lisp args, LispError *e, LispContext ctx) {
  (void)args;
  (void)e;
  (void)ctx;
  jumpPush(); // the list opens in *search*: CTRL-o comes back to here
  lspShowDiagnosticsList();
  return lisp_null();
}

/**
 * @brief Lisp function to show hover info (type/doc) for the symbol at the
 * cursor in the status bar. Async: see lsp_on_hover_response().
 * @return lisp_null()
 */
Lisp lspHover(Lisp args, LispError *e, LispContext ctx) {
  LspClient *lsp = lspActiveClient();
  EditorPane *active;
  struct buffer_t *buf;
  (void)args;
  (void)e;
  (void)ctx;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY)
    return lisp_null();

  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf)
    return lisp_null();

  lspRequestHover(lsp, buf, buf->y, buf->x);
  return lisp_null();
}

/**
 * @brief Lisp function to show the signature of the call the cursor is in,
 * with the current argument highlighted, in a popup above the cursor.
 * Async: see lsp_on_signature_help_response(). Also fired automatically on
 * "(" and "," unless (define LSP-SIGNATURE-HELP #f).
 * @return lisp_null()
 */
Lisp lspSignatureHelp(Lisp args, LispError *e, LispContext ctx) {
  LspClient *lsp = lspActiveClient();
  EditorPane *active;
  struct buffer_t *buf;
  (void)args;
  (void)e;
  (void)ctx;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY)
    return lisp_null();

  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf)
    return lisp_null();

  lspRequestSignatureHelp(lsp, buf, buf->y, buf->x);
  return lisp_null();
}

/**
 * @brief Lisp function to list the server's code actions at the cursor —
 * quick fixes for its line's diagnostics first, then refactorings — in a
 * popup; ENTER applies the chosen one (see lsp-apply-code-action).
 * @return lisp_null()
 */
Lisp lspCodeAction(Lisp args, LispError *e, LispContext ctx) {
  LspClient *lsp = lspActiveClient();
  EditorPane *active;
  struct buffer_t *buf;
  (void)args;
  (void)e;
  (void)ctx;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY) {
    editorSetStatusMessage("LSP not ready");
    return lisp_null();
  }

  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf || buf->type != FILE_BUFF)
    return lisp_null();

  lspRequestCodeAction(lsp, buf, buf->y, buf->x);
  return lisp_null();
}

/**
 * @brief Lisp function applying entry `index` of the last code-action
 * list — the code-action popup's on-select callback.
 * @param args Lisp list of 1 argument: (index)
 * @return lisp_null()
 */
Lisp lspApplyCodeAction_L(Lisp args, LispError *e, LispContext ctx) {
  (void)e;
  (void)ctx;
  if (!lisp_is_pair(args))
    return lisp_null();
  // NULL: the server that offered the actions (see lspApplyCodeAction()).
  lspApplyCodeAction(NULL, (int)lisp_int(lisp_car(args)));
  return lisp_null();
}

/**
 * @brief Lisp function to rename the symbol at the cursor across every
 * file the server reports. Prompts for the new name, then blocks briefly
 * (up to 3s — see lspAwaitResponse()) waiting for the server's
 * WorkspaceEdit, which is applied to every affected buffer (opening files
 * that aren't already open). Nothing is auto-saved — each touched buffer
 * is just marked dirty, same as any other edit.
 * @return lisp_null()
 */
Lisp lspRename(Lisp args, LispError *e, LispContext ctx) {
  LspClient *lsp = lspActiveClient();
  EditorPane *active;
  struct buffer_t *buf;
  Utf8Char *name_input;
  char *new_name;
  (void)args;
  (void)e;
  (void)ctx;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY) {
    editorSetStatusMessage("LSP not ready");
    return lisp_null();
  }

  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf)
    return lisp_null();

  name_input = editorPrompt("New name: %s (ESC to cancel)", NULL, 0);
  if (!name_input)
    return lisp_null();

  new_name = (char *)utf8ToString(name_input);
  gfree(name_input);
  if (new_name[0] == '\0') {
    gfree(new_name);
    return lisp_null();
  }

  lspRequestRename(lsp, buf, buf->y, buf->x, new_name);
  gfree(new_name);
  return lisp_null();
}

/**
 * @brief Lisp function to format the current buffer via the LSP server.
 * Blocks briefly (up to 3s) for the response — meant to be wired to the
 * "before-save" hook so the formatted result is what actually gets
 * written to disk, not the pre-format content. A no-op (silently) if LSP
 * isn't ready or the server doesn't support formatting.
 * @return lisp_null()
 */
Lisp lspFormatBuffer(Lisp args, LispError *e, LispContext ctx) {
  LspClient *lsp = lspActiveClient();
  EditorPane *active;
  struct buffer_t *buf;
  (void)args;
  (void)e;
  (void)ctx;
  if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY)
    return lisp_null();

  active = splitScreenGetActivePane();
  buf = bufferFindById(active->buffer_id);
  if (!buf || buf->type != FILE_BUFF)
    return lisp_null();

  lspRequestFormatting(lsp, buf);
  return lisp_null();
}

const char *lspStateName(const LspState state) {
  switch (state) {
  case LSP_INITIALIZING:
    return "starting";
  case LSP_READY:
    return "ready";
  case LSP_SHUTTING_DOWN:
    return "stopping";
  case LSP_SHUTDOWN:
    return "stopped";
  case LSP_NOT_STARTED:
  default:
    return "off";
  }
}

/**
 * @brief Lisp function: the language servers narval has started
 * @details (lsp-clients) — a list of ("command" "language-id" "state"),
 * one per server, state one of "off", "starting", "ready", "stopping",
 * "stopped" (a server that failed to start says "off").
 * @return Lisp list
 */
Lisp l_lspClients(Lisp args, LispError *e, LispContext ctx) {
  Lisp result = lisp_null();
  Lisp entry;
  const LspClient *lsp;
  int i;
  (void)args;
  (void)e;
  for (i = E.number_of_lsp_clients - 1; i >= 0; i--) {
    lsp = E.lsp_clients[i];
    if (!lsp)
      continue;
    entry = lisp_cons(lisp_make_string2(lspStateName(lsp->state), ctx), lisp_null(), ctx);
    entry = lisp_cons(lisp_make_string2(lsp->language_id, ctx), entry, ctx);
    entry = lisp_cons(lisp_make_string2(lsp->command, ctx), entry, ctx);
    result = lisp_cons(entry, result, ctx);
  }
  return result;
}

/**
 * @brief Defines this file's builtins in the Lisp environment.
 * @details Called by initBuiltins() (init.c); the name each builtin has in Lisp is the first argument.
 */
void builtinsLspRegisterBuiltins(void) {
  registerBuiltin("editor-auto-complete", editorAutoComplete);
  // registerBuiltin("lsp-complete",    lspComplete);
  registerBuiltin("lsp-definition", lspDefinition);
  registerBuiltin("lsp-hover", lspHover);
  registerBuiltin("lsp-references", lspReferences);
  registerBuiltin("lsp-diagnostics", lspDiagnostics);
  registerBuiltin("lsp-document-symbols", lspDocumentSymbols);
  registerBuiltin("lsp-workspace-symbols", lspWorkspaceSymbols);
  registerBuiltin("lsp-expand-macro", lspExpandMacro);
  registerBuiltin("lsp-struct-layout", lspStructLayout);
  registerBuiltin("lsp-incoming-calls", lspIncomingCalls);
  registerBuiltin("lsp-goto-location", lspGotoLocationBuiltin);
  registerBuiltin("lsp-signature-help", lspSignatureHelp);
  registerBuiltin("lsp-code-action", lspCodeAction);
  registerBuiltin("lsp-apply-code-action", lspApplyCodeAction_L);
  registerBuiltin("lsp-rename", lspRename);
  registerBuiltin("lsp-format-buffer", lspFormatBuffer);
  registerBuiltin("lsp-server", lspRegisterServer);
  registerBuiltin("lsp-clients", l_lspClients);
}
