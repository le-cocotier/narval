/**
 * @file buffer_lsp.c
 * @brief Which language server a buffer belongs to
 * @details Finding the client for a buffer, starting its server the first time a file for it is opened (asking
 * first, remembering the answer per project) and keeping the server in sync when a buffer changes. The
 * client itself is lsp_client.c.
 */

#include "../include/buffer.h"
#include "../include/buffer_internal.h"
#include "../include/completion.h"
#include "../include/define.h"
#include "../include/editor_op.h"
#include "../include/galloc.h"
#include "../include/input.h"
#include "../include/lsp_install.h"
#include "../include/os.h"
#include "../include/project.h"
#include "../include/project_files.h"
#include "../include/split_screen.h"
#include "../include/data.h"

#include <stdio.h>
#include <string.h>

/***********************************************************************************************************************
 *
 *                                                 extern definitions
 *
 **********************************************************************************************************************/

extern EditorConfig E;

/**
 * @brief Finds another FILE_BUFF buffer that's already LSP-synced
 * (b_lsp_open) for the same file, by full path
 * @details Now that the same file can be open in more than one buffer
 * (see bufferCreate()), this is what keeps LSP sync correct: a server
 * only expects one textDocument/didOpen per URI (and, symmetrically,
 * exactly one didClose once every buffer viewing it is gone) — it has
 * no notion of "narval has this file open twice." Both
 * bufferMaybeSyncLsp() and lspShutdown()'s didClose loop use this to
 * only actually notify the server on the first open / last close of a
 * given URI, regardless of how many buffers are viewing it or what
 * order they're processed in.
 * @param buf The buffer to find a sibling for (excluded from the search)
 * @return buffer_id of the other buffer, or -1 if none
 */
int bufferFindOtherLspOpen(struct buffer_t *buf) {
  int first_buffer_id;
  struct buffer_t *b;
  if (E.buffers == NULL || !buf->fullname)
    return -1;
  first_buffer_id = E.buffers->buffer_id;
  b = E.buffers;
  do {
    if (b->buffer_id != buf->buffer_id && b->type == FILE_BUFF &&
        b->b_lsp_open && b->fullname &&
        utf8StringCmp(b->fullname, buf->fullname) == 0) {
      return b->buffer_id;
    }
    b = b->next;
  } while (b->buffer_id != first_buffer_id);
  return -1;
}

/**
 * @brief Finds the registered lsp-server config matching a filename's
 * extension (see the Lisp `lsp-server` builtin), or NULL if none was
 * registered for it.
 * @note A buffer with no name at all (EXPLORER_BUFF: the explorer sidebar,
 * "*search*", "*tree*" — legitimately NULL fullname) has no extension and
 * so no server; utf8FilenameExtension() reports that rather than
 * dereferencing the NULL.
 */
struct lspServerConfig_t *lspServerConfigFor(Utf8Char *filename) {
  char ext[16];
  int i;
  if (!utf8FilenameExtension(filename, ext, sizeof(ext)))
    return NULL;

  for (i = 0; i < E.number_of_lsp_servers; i++)
    if (strcmp(E.lsp_servers[i].extension, ext) == 0)
      return &E.lsp_servers[i];
  return NULL;
}

/**
 * @brief The client for the server `cfg` names, or NULL if that server
 * hasn't been asked about yet this session.
 * @details One client per server command, not per lsp-server entry: a
 * server registered for several extensions (typescript-language-server for
 * ts and js, or nodejs's and angular's both naming it for ts) is one
 * process for all of them.
 */
LspClient *lspClientForConfig(const struct lspServerConfig_t *cfg) {
  int i;
  if (!cfg || !cfg->argv[0])
    return NULL;
  for (i = 0; i < E.number_of_lsp_clients; i++)
    if (strcmp(E.lsp_clients[i]->command, cfg->argv[0]) == 0)
      return E.lsp_clients[i];
  return NULL;
}

/**
 * @brief The client `buf`'s file belongs to (by its extension's
 * lsp-server), whatever its state, or NULL.
 * @note The type check stays first: only a FILE_BUFF is guaranteed a
 * fullname (a scratch EXPLORER_BUFF has it NULL by design).
 */
LspClient *lspClientForBuffer(struct buffer_t *buf) {
  if (!buf || buf->type != FILE_BUFF || !E.constantes.LSP)
    return NULL;
  return lspClientForConfig(lspServerConfigFor(buf->fullname));
}

/**
 * @brief The client of the buffer in the active pane, or NULL.
 */
LspClient *lspActiveClient(void) {
  EditorPane *active = splitScreenGetActivePane();
  return active ? lspClientForBuffer(bufferFindById(active->buffer_id)) : NULL;
}

/**
 * @brief A new, not yet started client for `cfg`'s server, registered in
 * E.lsp_clients. NULL when LSP_MAX_CLIENTS servers are already known.
 */
static LspClient *lspNewClient(const struct lspServerConfig_t *cfg) {
  LspClient *lsp;
  if (E.number_of_lsp_clients >= LSP_MAX_CLIENTS)
    return NULL;
  lsp = (LspClient *)gcalloc(1, sizeof(LspClient));
  if (!lsp)
    return NULL;
  lsp->state = LSP_NOT_STARTED;
  lsp->proc = NULL;
  lsp->sync_debounce_buffer_id = -1;
  strncpy(lsp->language_id, cfg->language_id, sizeof(lsp->language_id) - 1);
  strncpy(lsp->command, cfg->argv[0], sizeof(lsp->command) - 1);
  E.lsp_clients[E.number_of_lsp_clients++] = lsp;
  return lsp;
}

/**
 * @brief The first time a file whose extension has a registered lsp-server
 * is opened, ask whether to start that server and where the project root
 * is. Asked once per server: each language gets its own server, running
 * side by side, and a decline (or ESC) leaves that server's client in
 * LSP_SHUTDOWN so it isn't asked about again this session.
 * @details Inside a project the answer is remembered (project.c), so
 * the next session starts the server, or doesn't, without asking; the
 * project's LSP-ROOT answers for it. ESC isn't remembered.
 * @note Called before editorOpen() loads the buffer's content — it only
 * needs the filename, not the text. See bufferMaybeSyncLsp() for buffers
 * created *after* their server's already running, which does need the text
 * and so must run after editorOpen().
 */
void bufferMaybeStartLsp(struct buffer_t *buf) {
  struct lspServerConfig_t *cfg;
  LspClient *lsp;
  Utf8Char *answer;
  Utf8Char *default_root;
  Utf8Char *project_root;
  Utf8Char *root;
  char *root_str;
  char question[256];
  char known_root[OS_PATH_MAX];
  int known;
  if (!E.constantes.LSP)
    return;

  cfg = lspServerConfigFor(buf->filename);
  if (!cfg)
    return; // no server registered for this extension
  lsp = lspClientForConfig(cfg);
  if (lsp && lsp->state == LSP_SHUTDOWN && lsp->start_error[0] && !lsp->proc) {
    // It refused to initialize last time (lsp_on_initialize_error()):
    // whatever it lacked may be there now, so try again. Still failing,
    // it says why again.
    lsp->state = LSP_NOT_STARTED;
  }
  if (lsp && lsp->state != LSP_NOT_STARTED)
    return; // already asked about this server: running, starting or declined

  // LSP_NOT_STARTED: never asked yet, or asked again now that an install
  // offered for it has ended (lsp_install.c).
  if (!lsp)
    lsp = lspNewClient(cfg);
  if (!lsp) {
    editorSetStatusMessage("Too many language servers (%d) - not starting %s",
                           LSP_MAX_CLIENTS, cfg->argv[0]);
    return;
  }

  // Declined in this project (or its LSP-ROOT is #f): not even an install.
  known = projectLspRoot(buf, cfg->argv[0], known_root, sizeof(known_root));
  if (known == 0) {
    lsp->state = LSP_SHUTDOWN;
    return;
  }

  // Not on PATH: offer to install it instead. A yes starts the install,
  // and asks the question below once it's done.
  if (lspInstallOffer(buf, cfg)) {
    lsp->state = LSP_SHUTDOWN;
    return;
  }

  if (known == 1) {
    if (lspStart(lsp, known_root, cfg->argv) != 0) {
      editorSetStatusMessage("Failed to start %s", cfg->argv[0]);
      lsp->state = LSP_SHUTDOWN; // don't ask again this session
    }
    return;
  }

  // The server's name in the question: with several languages it's no
  // longer obvious which one is meant. No % from the command: the
  // question is a format string.
  snprintf(question, sizeof(question),
           "Start the %s language server for this project? (y/n): %%u",
           strchr(cfg->argv[0], '%') ? "configured" : cfg->argv[0]);
  answer = editorPrompt(question, NULL, 0);
  if (!answer || answer->length != 1 ||
      (answer->character[0] != 'y' && answer->character[0] != 'Y')) {
    if (answer) // a no, not ESC: not asked again in this project either
      projectLspRemember(buf, cfg->argv[0], NULL);
    gfree(answer);
    lsp->state = LSP_SHUTDOWN; // declined — don't ask again this session
    return;
  }
  gfree(answer);

  // The project's root when there is one, else the file's directory.
  project_root = known_root[0] ? stringToUtf8((unsigned char *)known_root) : NULL;
  default_root = project_root ? project_root : buf->path ? buf->path : buf->fullname;
  root = editorPrompt("Project root: %u", default_root,
                      1); // bPathMode=1: Tab completes paths
  gfree(project_root);
  if (!root) {
    lsp->state = LSP_SHUTDOWN;
    return;
  }

  root_str = (char *)utf8ToString(root);
  gfree(root);

  if (lspStart(lsp, root_str, cfg->argv) != 0) {
    editorSetStatusMessage("Failed to start %s", cfg->argv[0]);
    lsp->state = LSP_SHUTDOWN; // don't ask again this session
  } else {
    projectLspRemember(buf, cfg->argv[0], root_str);
  }

  gfree(root_str);
}

/**
 * @brief Syncs a newly-opened buffer with its LSP server when that server
 * is already running (e.g. a second file opened after the first one
 * started it).
 * @note Must run after editorOpen() — it sends the buffer's actual text,
 * so the rows need to already be loaded. The one-time startup flow in
 * bufferMaybeStartLsp() runs *before* editorOpen() instead, since the
 * retroactive didOpen loop in lsp_on_initialize_response() (which fires
 * once the handshake completes, well after this buffer's own
 * bufferCreate() call has fully returned) covers the very first buffer.
 */
void bufferMaybeSyncLsp(struct buffer_t *buf) {
  LspClient *lsp = lspClientForBuffer(buf);
  if (!lsp || lsp->state != LSP_READY)
    return; // none, declined, or not ready yet — the retroactive didOpen
            // loop will cover it
  if (buf->b_lsp_open)
    return; // already synced

  // Same file already open (and synced) in another buffer — the server
  // only expects one didOpen per URI, so just piggyback on that
  // buffer's already-open document instead of sending a second one.
  if (bufferFindOtherLspOpen(buf) != -1) {
    buf->b_lsp_open = 1;
    buf->lsp_synced_seq = buf->edit_seq;
    return;
  }

  lspDidOpen(lsp, buf);
  buf->b_lsp_open = 1;
  buf->lsp_synced_seq = buf->edit_seq;
}
