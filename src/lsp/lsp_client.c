/**
 * @file lsp_client.c
 * @brief The language-server client: the server process, the protocol and what the server sends
 * @details Starting and stopping a server, the initialize handshake, the framing of the JSON-RPC stream, the
 * dispatch of every message the server sends (responses, notifications, requests of its own), the
 * diagnostics cache, and the debounces that decide when a completion or a resync is sent. See
 * lsp_internal.h for how the four lsp_*.c files divide the client.
 */

#include "lsp/completion.h"
#include "lsp/lsp_compile.h"
#include "lsp/lsp_internal.h"
#include "lsp/lsp_highlight.h"
#include "builtins/builtins.h"
#include "base/debug_log.h"
#include "base/define.h"
#include "core/editor_op.h"
#include "base/galloc.h"
#include "lsp/lsp_ui.h"
#include "os/os.h"
#include "core/output.h"
#include "base/project_files.h"
#include "ui/split_screen.h"
#include "base/utils.h"
#include "base/cJSON.h"
#include "base/json_arena.h"
#include "core/data.h"

#include <string.h>

extern EditorConfig E;

/**
 * @brief Monotonic clock in milliseconds, used for the completion debounce
 * timer. Immune to wall-clock adjustments, unlike time()/gettimeofday().
 */
static long monotonic_ms(void)
{
    return (long) os_monotonic_ms();
}

void lsp_send(const LspClient *lsp, const char *json)
{
    jsonRpcWrite(lsp->proc, json, "LSP");
}

/**
 * @brief Answers a request the *server* sent us (workspace/applyEdit, ...).
 * Takes ownership of `result` (NULL = JSON null) and of `error`; at most
 * one of the two is non-NULL.
 */
static void lsp_send_response(const LspClient *lsp, const cJSON *id, cJSON *result,
                              cJSON *error)
{
    cJSON *root;
    char *msg;
    root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddItemToObject(root, "id", cJSON_Duplicate(id, 1));
    if (error)
        cJSON_AddItemToObject(root, "error", error);
    else
        cJSON_AddItemToObject(root, "result", result ? result : cJSON_CreateNull());
    msg = cJSON_PrintUnformatted(root);
    lsp_send(lsp, msg);
    gfree(msg);
    cJSON_Delete(root);
}

// ─── Diagnostics cache ─────────────────────────────────────────────────────
// The server's own diagnostics, verbatim, per document. A code-action
// request has to hand back the exact diagnostic objects the server
// published (clangd looks its fixes up by range + full message), which
// DiagnosticList's one-line, display-only copy can't reproduce. Kept as the
// message's text, parsed only when a code action asks: a big header's are
// megabytes, published after every pause in typing, and its tree lives in
// the message arena (base/json_arena.h), gone once the message is handled.

typedef struct
{
    char *uri;
    char *message; // the publishDiagnostics message, owned
    cJSON *root;   // `message` parsed, once asked for; owned
} LspDiagCache;

static LspDiagCache *g_diag_cache = NULL;

static int g_diag_cache_count = 0;

// Turns the columns lspParseDiagnostics() read for `buf`, which are in the
// server's units, into character indexes.
static void lsp_diagnostic_columns(const LspClient *lsp, const struct buffer_t *buf)
{
    Diagnostic *d;
    int i;
    for (i = 0; buf && i < E.lsp_diagnostics.count; i++)
    {
        d = &E.lsp_diagnostics.entries[i];
        if (d->buffer_id != buf->buffer_id)
            continue;
        d->col_start = lspBufferColumn(lsp, buf, d->line, d->col_start);
        // A range over several lines has its end column on the last one, which
        // isn't kept: it is converted with the first line, an approximation.
        d->col_end = lspBufferColumn(lsp, buf, d->line, d->col_end);
    }
}

static void lsp_cache_diagnostics(const char *uri, const char *message)
{
    int i;
    LspDiagCache *grown;
    char *copy = utilStrdup(message);
    if (!copy)
        return;
    for (i = 0; i < g_diag_cache_count; i++)
    {
        if (strcmp(g_diag_cache[i].uri, uri) == 0)
        {
            gfree(g_diag_cache[i].message);
            cJSON_Delete(g_diag_cache[i].root);
            g_diag_cache[i].message = copy;
            g_diag_cache[i].root = NULL;
            return;
        }
    }
    grown = grealloc(g_diag_cache, sizeof(LspDiagCache) * (size_t) (g_diag_cache_count + 1));
    if (!grown)
    {
        gfree(copy);
        return;
    }
    g_diag_cache = grown;
    g_diag_cache[g_diag_cache_count].uri = utilStrdup(uri);
    g_diag_cache[g_diag_cache_count].message = copy;
    g_diag_cache[g_diag_cache_count].root = NULL;
    g_diag_cache_count++;
}

const cJSON *lsp_cached_diagnostics(const char *uri)
{
    int i;
    LspDiagCache *c;
    for (i = 0; i < g_diag_cache_count; i++)
    {
        c = &g_diag_cache[i];
        if (strcmp(c->uri, uri) != 0)
            continue;
        // Parsed with the ordinary allocator: it outlives any message.
        if (!c->root)
            c->root = cJSON_Parse(c->message);
        return c->root ? cJSON_GetObjectItem(cJSON_GetObjectItem(c->root, "params"), "diagnostics")
                       : NULL;
    }
    return NULL;
}

static void lsp_free_diag_cache(void)
{
    int i;
    for (i = 0; i < g_diag_cache_count; i++)
    {
        gfree(g_diag_cache[i].uri);
        gfree(g_diag_cache[i].message);
        cJSON_Delete(g_diag_cache[i].root);
    }
    gfree(g_diag_cache);
    g_diag_cache = NULL;
    g_diag_cache_count = 0;
}

/**
 * @brief Records how the server wants documents synced, from the
 * capabilities in its initialize response.
 * @details textDocumentSync is either a number or an object with a
 * "change" field: 1 is full text, 2 is incremental. positionEncoding is
 * only present when the server picked one of the encodings we offered.
 */
static void lspReadSyncCapabilities(LspClient *lsp, cJSON *caps)
{
    cJSON *sync;
    cJSON *change;
    cJSON *encoding;
    cJSON *hints;
    lsp->sync_incremental = 0;
    lsp->utf8_positions = 0;
    lsp->inlay_hints = 0;
    lspHighlightReadCapabilities(lsp, caps);
    if (!caps)
        return;
    sync = cJSON_GetObjectItem(caps, "textDocumentSync");
    change = (sync && cJSON_IsObject(sync)) ? cJSON_GetObjectItem(sync, "change") : sync;
    if (change && cJSON_IsNumber(change) && change->valueint == 2)
        lsp->sync_incremental = 1;
    encoding = cJSON_GetObjectItem(caps, "positionEncoding");
    if (encoding && cJSON_IsString(encoding) && strcmp(encoding->valuestring, "utf-8") == 0)
        lsp->utf8_positions = 1;
    // true, or an options object: either way it answers textDocument/inlayHint.
    hints = cJSON_GetObjectItem(caps, "inlayHintProvider");
    lsp->inlay_hints = hints && !cJSON_IsFalse(hints);
}

/**
 * @brief The server answered `initialize` with an error: it won't serve
 * anything (typescript-language-server without a TypeScript it accepts
 * answers every later request with an empty result). Says why on the
 * status line instead of going on as if it had started.
 * @note Called from lspFeed(), inside lspPoll()'s read loop: the process
 * is only killed here, and released by lspPoll() once its output ends.
 */
static void lsp_on_initialize_error(LspClient *lsp, cJSON *error)
{
    static const char prefix[] = "Request initialize failed with message: ";
    cJSON *message;
    const char *text;
    size_t len;
    message = cJSON_GetObjectItem(error, "message");
    text = message && cJSON_IsString(message) && message->valuestring[0]
               ? message->valuestring : "the server refused to initialize";
    // typescript-language-server wraps its reason in this: the reason is
    // what fits on the status line.
    if (strncmp(text, prefix, sizeof(prefix) - 1) == 0)
        text += sizeof(prefix) - 1;

    len = strlen(text);
    if (len >= sizeof(lsp->start_error))
    {
        // Cut on a UTF-8 character boundary.
        len = sizeof(lsp->start_error) - 1;
        while (len > 0 && ((unsigned char) text[len] & 0xC0) == 0x80)
            len--;
    }
    memcpy(lsp->start_error, text, len);
    lsp->start_error[len] = '\0';

    logError("[lsp] %s failed to initialize: %s", lsp->command, lsp->start_error);
    editorSetStatusMessage("%s failed to start: %s", lsp->command, lsp->start_error);

    // No `initialized`, and not READY: nothing more is sent to it.
    lsp->state = LSP_SHUTDOWN;
    lsp->pending_count = 0;
    if (lsp->proc)
        os_proc_kill(lsp->proc);
}

static void lsp_on_initialize_response(LspClient *lsp, const char *result_json)
{
    cJSON *init_root;
    cJSON *result;
    cJSON *caps;
    cJSON *comp_provider;
    cJSON *trig;
    cJSON *item;
    cJSON *root;
    char *msg;
    int first_buffer_id;
    struct buffer_t* b;
    cJSON *error;
    init_root = lspMessageParse(result_json);
    error = init_root ? cJSON_GetObjectItem(init_root, "error") : NULL;
    if (error)
    {
        lsp_on_initialize_error(lsp, error);
        lspMessageFree(init_root);
        return;
    }

    // Pull completionProvider.triggerCharacters out of the server's own
    // capabilities instead of assuming word-char completion covers
    // everything — a server that only ever completes after punctuation
    // (e.g. "." for member access) would otherwise never get asked.
    lsp->num_trigger_chars = 0;
    if (init_root)
    {
        result = cJSON_GetObjectItem(init_root, "result");
        caps = result ? cJSON_GetObjectItem(result, "capabilities") : NULL;
        comp_provider = caps ? cJSON_GetObjectItem(caps, "completionProvider") : NULL;
        trig = comp_provider ? cJSON_GetObjectItem(comp_provider, "triggerCharacters") : NULL;
        if (trig && cJSON_IsArray(trig))
        {
            cJSON_ArrayForEach(item, trig)
            {
                if (lsp->num_trigger_chars >= LSP_MAX_TRIGGER_CHARS) break;
                if (!cJSON_IsString(item) || !item->valuestring[0]) continue;
                strncpy(lsp->trigger_chars[lsp->num_trigger_chars],
                        item->valuestring, LSP_TRIGGER_CHAR_MAXLEN - 1);
                lsp->trigger_chars[lsp->num_trigger_chars][LSP_TRIGGER_CHAR_MAXLEN - 1] = '\0';
                lsp->num_trigger_chars++;
            }
        }
        lspReadSyncCapabilities(lsp, caps);
        lspMessageFree(init_root);
    }
    if (lsp->num_trigger_chars == 0)
    {
        // Server didn't advertise any (or the response didn't parse) — "."
        // alone still covers member-access completion in most languages.
        strcpy(lsp->trigger_chars[0], ".");
        lsp->num_trigger_chars = 1;
    }

    root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", "initialized");
    cJSON_AddItemToObject(root, "params", cJSON_CreateObject());

    msg = cJSON_PrintUnformatted(root);
    lsp_send(lsp, msg);
    gfree(msg);
    cJSON_Delete(root);

    lspCompileForget(lsp); // a new process: it was told nothing yet
    lsp->state = LSP_READY;
    logInfo("[lsp] %s ready", lsp->command);
    runHooks("lsp-ready", lisp_null());

    // Now (and only now) it's safe to open any buffers created before the
    // handshake finished — e.g. the very buffer that triggered lspStart.
    // Only buffers with a registered server: didOpen'ing everything (e.g.
    // the splash screen) sent clangd a "file" it can't compile, producing
    // a spurious diagnostic entry for a buffer the user never asked about.
    if (E.buffers != NULL)
    {
        first_buffer_id = E.buffers->buffer_id;
        b = E.buffers;
        do
        {
            // Same match as bufferMaybeSyncLsp(): a buffer opened in this
            // window (before the handshake completed) whose own
            // registered server isn't the one that just came up must not
            // be pushed to it either — a .tex buffer opened while
            // clangd's handshake was still in flight used to get
            // didOpen'd to clangd, tagged with clangd's own language_id.
            //
            // The type check has to stay *before* lspServerConfigFor():
            // only a FILE_BUFF is guaranteed a fullname, and a scratch
            // EXPLORER_BUFF (the explorer sidebar, "*search*", "*tree*")
            // has it NULL by design. Hoisting the lookup out of the &&
            // short-circuit — which is exactly what 84b881b did — walked
            // every buffer in the list and dereferenced that NULL the
            // moment a handshake completed with a sidebar open.
            if (b->type == FILE_BUFF && !b->b_lsp_open &&
                lspClientForBuffer(b) == lsp)
            {
                // Same reasoning as bufferMaybeSyncLsp(): if another
                // buffer already has this exact file open and synced,
                // don't send a second didOpen for the same URI.
                if (bufferFindOtherLspOpen(b) != -1)
                    b->b_lsp_open = 1;
                else
                {
                    lspDidOpen(lsp, b);
                    b->b_lsp_open = 1;
                }
                b->lsp_synced_seq = b->edit_seq;
            }
            b = b->next;
        } while (b->buffer_id != first_buffer_id);
    }
}

/**
 * @brief Register a callback to be invoked when a response with this id arrives.
 */
void lsp_track_pending(LspClient *lsp, const int id, void (*callback)(LspClient*, const char*))
{
    if (lsp->pending_count >= LSP_MAX_PENDING)
    {
        appDebug("[LSP] pending table full, dropping tracking for id %d\n", id);
        return;
    }
    lsp->pending[lsp->pending_count].id = id;
    lsp->pending[lsp->pending_count].callback = callback;
    lsp->pending_count++;
}

/**
 * @brief Find and remove a pending entry by id; returns its callback, or NULL if not found.
 */
static void (*lsp_pop_pending(LspClient *lsp, const int id))(LspClient*, const char*)
{
    int i;
    void (*cb)(LspClient*, const char*);
    for (i = 0; i < lsp->pending_count; i++)
    {
        if (lsp->pending[i].id == id)
        {
            cb = lsp->pending[i].callback;
            // swap-remove
            lsp->pending[i] = lsp->pending[lsp->pending_count - 1];
            lsp->pending_count--;
            return cb;
        }
    }
    return NULL;
}

static void lsp_on_message(void *ctx, const char *body)
{
    appDebug("[LSP ←] %s\n", body);
    lspHandleMessage(ctx, body);
}

void lspFeed(LspClient *lsp, const char *data, size_t len)
{
    jsonRpcStreamFeed(&lsp->recv, data, len, lsp_on_message, lsp);
}

/**
 * @brief Answers a request the server sent us. Only workspace/applyEdit
 * (how clangd's tweaks, run through workspace/executeCommand, deliver
 * their edit) and workspace/configuration need real answers; the
 * registration/progress bookkeeping a server may ask for gets a null
 * result, and anything else "method not found" — a server blocks waiting
 * on every one of these, so none may go unanswered.
 */
static void lsp_handle_server_request(LspClient *lsp, const cJSON *id, const char *method,
                                      const cJSON *params)
{
    cJSON *result;
    cJSON *error;
    cJSON *items;
    int applied;
    int i;
    if (strcmp(method, "workspace/applyEdit") == 0)
    {
        applied = params && applyWorkspaceEdit(lsp, cJSON_GetObjectItem(params, "edit")) > 0;
        result = cJSON_CreateObject();
        cJSON_AddBoolToObject(result, "applied", applied);
        lsp_send_response(lsp, id, result, NULL);
    }
    else if (strcmp(method, "workspace/configuration") == 0)
    {
        result = cJSON_CreateArray();
        items = params ? cJSON_GetObjectItem(params, "items") : NULL;
        for (i = 0; items && i < cJSON_GetArraySize(items); i++)
            cJSON_AddItemToArray(result, cJSON_CreateNull());
        lsp_send_response(lsp, id, result, NULL);
    }
    else if (strcmp(method, "window/workDoneProgress/create") == 0 ||
             strcmp(method, "client/registerCapability") == 0 ||
             strcmp(method, "client/unregisterCapability") == 0 ||
             strcmp(method, "workspace/semanticTokens/refresh") == 0)
    {
        if (strcmp(method, "workspace/semanticTokens/refresh") == 0)
            lspHighlightRefresh(lsp);
        lsp_send_response(lsp, id, NULL, NULL);
    }
    else
    {
        error = cJSON_CreateObject();
        cJSON_AddNumberToObject(error, "code", -32601);
        cJSON_AddStringToObject(error, "message", "Method not found");
        lsp_send_response(lsp, id, NULL, error);
    }
}

// The message lspHandleMessage() is dispatching, as a string and as the tree
// parsed from it: what lspMessageParse() hands the handlers. A handler that
// waits for another reply (lspAwaitResponse) dispatches that one inside its
// own, so lspHandleMessage() saves and restores these around each message.
static const char *g_dispatch_json = NULL;
static cJSON *g_dispatch_root = NULL;

cJSON *lspMessageParse(const char *json)
{
    if (json && json == g_dispatch_json)
        return g_dispatch_root;
    return cJSON_Parse(json);
}

void lspMessageFree(cJSON *root)
{
    if (root && root != g_dispatch_root)
        cJSON_Delete(root);
}

/**
 * @brief Dispatches one fully-parsed JSON-RPC message: either a response
 * (matched by id to a pending request) or a server-initiated notification.
 * @details The message is parsed once, here: the handlers it reaches parse
 * `json` through lspMessageParse(), which gives them this tree.
 */
void lspHandleMessage(LspClient *lsp, const char *json)
{
    cJSON *root;
    const char *outer_json = g_dispatch_json;
    cJSON *outer_root = g_dispatch_root;
    cJSON *id;
    cJSON *method;
    cJSON *params;
    void (*callback)(LspClient*, const char*);
    const char *method_str;
    cJSON *uri_item;
    int buffer_id;
    // The tree goes into the message arena: nothing of it may outlive this
    // call (a handler keeps a cJSON_Duplicate() or a copy of the text).
    jsonArenaBegin();
    root = cJSON_Parse(json);
    jsonArenaPause();
    if (!root)
    {
        jsonArenaEnd();
        return;
    }
    g_dispatch_json = json;
    g_dispatch_root = root;

    id = cJSON_GetObjectItem(root, "id");
    method = cJSON_GetObjectItem(root, "method");
    params = cJSON_GetObjectItem(root, "params");

    if (id && method && cJSON_IsString(method))
    {
        // A request *from* the server: it has both an id (from its own
        // numbering, unrelated to ours) and a method.
        lsp_handle_server_request(lsp, id, method->valuestring, params);
    }
    else if (id && cJSON_IsNumber(id))
    {
        // A response to something we sent — dispatch by id, not by method
        callback = lsp_pop_pending(lsp, id->valueint);
        if (callback)
            callback(lsp, json); // full message — lspParseCompletion pulls "result" itself
    }
    else if (method && cJSON_IsString(method))
    {
        // A genuine server-initiated notification
        method_str = method->valuestring;
        if (strcmp(method_str, "textDocument/publishDiagnostics") == 0 && params)
        {
            uri_item = cJSON_GetObjectItem(params, "uri");
            if (uri_item && cJSON_IsString(uri_item))
            {
                buffer_id = lsp_find_buffer_id_by_uri(uri_item->valuestring);
                if (buffer_id >= 0)
                {
                    lspParseDiagnostics(json, &E.lsp_diagnostics, buffer_id);
                    lsp_diagnostic_columns(lsp, bufferFindById(buffer_id));
                }
                lsp_cache_diagnostics(uri_item->valuestring, json);
            }
        }
    }

    g_dispatch_json = outer_json;
    g_dispatch_root = outer_root;
    cJSON_Delete(root); // what handlers added to it was galloc'd
    jsonArenaEnd();
}

int lspStart(LspClient *lsp, const char *project_root, char *const server_argv[])
{
    OsSpawn spawn;
    OsFileInfo root_info;
    const char *debug_log;
    char root_uri[PATH_MAX + 8];
    int init_id;
    cJSON *req;
    cJSON *params;
    cJSON *caps;
    cJSON *td_caps;
    cJSON *comp_caps;
    cJSON *comp_item;
    cJSON *general;
    cJSON *encodings;
    cJSON *hover_caps;
    cJSON *sym_caps;
    cJSON *formats;
    cJSON *sig_caps;
    cJSON *sig_info;
    cJSON *param_info;
    cJSON *action_caps;
    cJSON *literal;
    cJSON *kind_caps;
    cJSON *kinds;
    cJSON *ws_caps;
    cJSON *ws_edit;
    char *msg;
    if (!lsp || !project_root || !server_argv || !server_argv[0])
        return -1;

    // stdin/stdout carry the JSON-RPC transport. stderr would otherwise
    // land on the terminal we're drawing on, and language servers log to
    // it freely (clangd emits a line per request at its default level): a
    // normal build discards it, an APP_DEBUG one appends it to the same
    // ~/.narval/debug.log appDebug() writes to, where it's readable.
    memset(&spawn, 0, sizeof(spawn));
    spawn.argv = (const char *const *) server_argv;
    spawn.stdin_pipe = 1;
    // No controlling terminal: a server (or a compiler, git, ssh it runs)
    // that touched /dev/tty from its background process group was stopped
    // by SIGTTIN/SIGTTOU, and a stopped server never reads its stdin again.
    spawn.no_prompt = 1;
    // In the project, not wherever narval was started: a server that
    // takes relative paths (ngserver's --ngProbeLocations node_modules)
    // or looks for its config from its own directory finds the project's.
    // A root that isn't a directory (a file's path typed at the prompt)
    // keeps the editor's: chdir() failing there would end the server.
    if (os_file_info(project_root, &root_info) == 0 && root_info.is_dir)
        spawn.cwd = project_root;
    debug_log = appDebugLogPath();
    spawn.stderr_mode = debug_log ? OS_STDERR_FILE : OS_STDERR_DISCARD;
    spawn.stderr_file = debug_log;
    lsp->proc = os_proc_spawn(&spawn);
    if (lsp->proc)
    {
        lsp->next_id = 1;
        lsp->write_stall_ms = 0;
        lsp->state = LSP_INITIALIZING;
        lsp->pending_count = 0;
        // A restart (after a failed initialize, or an install) can find
        // the last run's partial message still buffered.
        jsonRpcStreamFree(&lsp->recv);
        lsp->start_error[0] = '\0';
        lsp->completion_debounce_pending = 0;
        lsp->completion_debounce_deadline_ms = 0;
        lsp->completion_latest_request_id = 0;

        lspPathToUri(project_root, root_uri, sizeof(root_uri));

        init_id = lsp->next_id++;

        req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "jsonrpc", "2.0");
        cJSON_AddNumberToObject(req, "id", init_id);
        cJSON_AddStringToObject(req, "method", "initialize");

        params = cJSON_CreateObject();
        cJSON_AddNumberToObject(params, "processId", (double) os_getpid());
        cJSON_AddStringToObject(params, "rootUri", root_uri);

        caps = cJSON_CreateObject();
        td_caps = cJSON_CreateObject();
        comp_caps = cJSON_CreateObject();
        comp_item = cJSON_CreateObject();

        cJSON_AddBoolToObject(comp_item, "snippetSupport", E.constantes.LSP_SNIPPETS ? 1 : 0);
        cJSON_AddBoolToObject(comp_item, "commitCharactersSupport", 0);
        cJSON_AddItemToObject(comp_caps, "completionItem", comp_item);
        cJSON_AddItemToObject(td_caps, "completion", comp_caps);
        // Plain text first: hover is shown as-is in a popup, and markdown
        // would leave it full of ``` fences and ### headings.
        hover_caps = cJSON_CreateObject();
        formats = cJSON_CreateArray();
        cJSON_AddItemToArray(formats, cJSON_CreateString("plaintext"));
        cJSON_AddItemToArray(formats, cJSON_CreateString("markdown"));
        cJSON_AddItemToObject(hover_caps, "contentFormat", formats);
        cJSON_AddItemToObject(td_caps, "hover", hover_caps);

        sig_caps = cJSON_CreateObject();
        sig_info = cJSON_CreateObject();
        param_info = cJSON_CreateObject();
        cJSON_AddBoolToObject(param_info, "labelOffsetSupport", 1);
        cJSON_AddItemToObject(sig_info, "parameterInformation", param_info);
        formats = cJSON_CreateArray();
        cJSON_AddItemToArray(formats, cJSON_CreateString("plaintext"));
        cJSON_AddItemToObject(sig_info, "documentationFormat", formats);
        cJSON_AddBoolToObject(sig_info, "activeParameterSupport", 1);
        cJSON_AddItemToObject(sig_caps, "signatureInformation", sig_info);
        cJSON_AddItemToObject(td_caps, "signatureHelp", sig_caps);

        // Literal CodeActions (with their edit inline) rather than bare
        // Commands — without this clangd answers with commands only, and
        // every quick fix becomes an extra executeCommand round-trip.
        action_caps = cJSON_CreateObject();
        literal = cJSON_CreateObject();
        kind_caps = cJSON_CreateObject();
        kinds = cJSON_CreateArray();
        cJSON_AddItemToArray(kinds, cJSON_CreateString("quickfix"));
        cJSON_AddItemToArray(kinds, cJSON_CreateString("refactor"));
        cJSON_AddItemToArray(kinds, cJSON_CreateString("source"));
        cJSON_AddItemToObject(kind_caps, "valueSet", kinds);
        cJSON_AddItemToObject(literal, "codeActionKind", kind_caps);
        cJSON_AddItemToObject(action_caps, "codeActionLiteralSupport", literal);
        cJSON_AddItemToObject(td_caps, "codeAction", action_caps);
        cJSON_AddItemToObject(td_caps, "definition", cJSON_CreateObject());
        // The tree form: the outline then shows a struct's fields under it.
        sym_caps = cJSON_CreateObject();
        cJSON_AddBoolToObject(sym_caps, "hierarchicalDocumentSymbolSupport", 1);
        cJSON_AddItemToObject(td_caps, "documentSymbol", sym_caps);
        cJSON_AddItemToObject(td_caps, "inlayHint", cJSON_CreateObject());
        cJSON_AddItemToObject(td_caps, "documentHighlight", cJSON_CreateObject());
        cJSON_AddItemToObject(td_caps, "semanticTokens", lspHighlightTokensCapabilities());
        cJSON_AddItemToObject(td_caps, "publishDiagnostics", cJSON_CreateObject());
        cJSON_AddItemToObject(caps, "textDocument", td_caps);

        // workspace/applyEdit is how commands (clangd's tweaks) hand back
        // their edits — see lsp_handle_server_request().
        ws_caps = cJSON_CreateObject();
        cJSON_AddBoolToObject(ws_caps, "applyEdit", 1);
        ws_edit = cJSON_CreateObject();
        cJSON_AddBoolToObject(ws_edit, "documentChanges", 1);
        cJSON_AddItemToObject(ws_caps, "workspaceEdit", ws_edit);
        cJSON_AddItemToObject(ws_caps, "semanticTokens", lspHighlightWorkspaceCapabilities());
        cJSON_AddItemToObject(caps, "workspace", ws_caps);

        // Request UTF-8 code-point positions instead of UTF-16 code units
        // (LSP 3.17+, clangd 15+ support this) — this matches your Utf8Char
        // model exactly, so a "character" position == an index into
        // row->characters[], with no UTF-16 surrogate-pair conversion needed.
        general = cJSON_CreateObject();
        encodings = cJSON_CreateArray();
        cJSON_AddItemToArray(encodings, cJSON_CreateString("utf-8"));
        cJSON_AddItemToObject(general, "positionEncodings", encodings);
        cJSON_AddItemToObject(caps, "general", general);

        cJSON_AddItemToObject(params, "capabilities", caps);
        cJSON_AddItemToObject(req, "params", params);

        msg = cJSON_PrintUnformatted(req);
        lsp_send(lsp, msg);
        lsp_track_pending(lsp, init_id, lsp_on_initialize_response);

        gfree(msg);
        cJSON_Delete(req);

        logInfo("[lsp] started %s in %s", server_argv[0], project_root);
        return 0;
    }

    logError("[lsp] couldn't start %s", server_argv[0]);
    return -1;
}

int lsp_message_id(const char *message_json)
{
    cJSON *root = lspMessageParse(message_json);
    const cJSON *id = root ? cJSON_GetObjectItem(root, "id") : NULL;
    const int value = cJSON_IsNumber(id) ? id->valueint : -1;
    lspMessageFree(root);
    return value;
}

int lspAwaitResponse(LspClient *lsp, const int request_id, const int timeout_ms)
{
    long deadline;
    int still_pending;
    int i;
    OsStream *out[1];
    int ready;
    if (!lsp || !lsp->proc)
        return 0;

    deadline = monotonic_ms() + timeout_ms;
    while (monotonic_ms() < deadline && lsp->proc)
    {
        // The request itself may still be queued (os_proc_write()).
        os_proc_flush(lsp->proc);
        still_pending = 0;
        for (i = 0; i < lsp->pending_count; i++)
        {
            if (lsp->pending[i].id == request_id) { still_pending = 1; break; }
        }
        if (!still_pending)
            return 1;

        out[0] = os_proc_output(lsp->proc);
        if (os_wait(out, 1, 50, &ready) > 0)
            lspPoll(lsp);
    }
    return 0;
}

// ─── Completion debounce ───────────────────────────────────────────────────
//
// editorProcessKeypress() used to call lspDidChange + lspRequestCompletion
// synchronously on every word-char keystroke — a full-document resync plus
// a completion round-trip per character typed, with no way to drop a
// request once a newer one made it stale. These three functions replace
// that: the input path just (re)starts an idle timer, and the actual
// request only goes out once typing pauses for LSP_COMPLETION_DEBOUNCE_MS.

/**
 * @brief Sends the actual didChange+completion round-trip for whichever
 * buffer is active right now (recomputed at fire time, not at the moment
 * the keystroke that scheduled us happened, so it always reflects the
 * current cursor position).
 */
static void lsp_fire_completion_now(void)
{
    LspClient *lsp = lspActiveClient();
    EditorPane *active;
    struct buffer_t *buf;
    if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY)
        return;

    active = splitScreenGetActivePane();
    buf = bufferFindById(active->buffer_id);
    if (!buf || buf->type != FILE_BUFF || !buf->b_lsp_open)
        return;

    lspDidChange(lsp, buf);
    buf->lsp_synced_seq = buf->edit_seq;
    lspRequestCompletion(lsp, buf, buf->y, buf->x,
                          active->cursor_x + active->origin_x + editorGutterWidth(buf),
                          active->cursor_y + active->origin_y);
}

void lspScheduleCompletion(void)
{
    LspClient *lsp = lspActiveClient();
    if (!lsp) return;
    lsp->completion_debounce_pending = 1;
    lsp->completion_debounce_deadline_ms = monotonic_ms() + LSP_COMPLETION_DEBOUNCE_MS;
}

void lspCancelScheduledCompletion(void)
{
    LspClient *lsp = lspActiveClient();
    if (!lsp) return;
    lsp->completion_debounce_pending = 0;
}

/**
 * @brief Call once per editorRunLoop iteration. A no-op unless a completion
 * was scheduled and its idle deadline has passed.
 */
void lspCompletionDebounceTick(void)
{
    LspClient *lsp = lspActiveClient();
    if (!lsp || !lsp->completion_debounce_pending)
        return;
    if (monotonic_ms() < lsp->completion_debounce_deadline_ms)
        return;

    lsp->completion_debounce_pending = 0;
    lsp_fire_completion_now();
}

/**
 * @brief Call once per editorRunLoop iteration, alongside
 * lspCompletionDebounceTick(). A no-op unless the active buffer's `dirty`
 * counter has moved past what was last sent to the server.
 * @details Exists because completion is armed only by word-char/trigger-char
 * keystrokes (see should_trigger_completion in input.c) — deleting text,
 * undo/redo, paste, and kill-region never go through that path, so without
 * this they'd never resync the document at all, and the server would keep
 * reporting diagnostics against stale content (e.g. an "unused include"
 * hint for a #include line that's already been deleted) until some
 * unrelated keystroke elsewhere happened to trigger completion. Debounced
 * the same way completion is, just against buf->dirty instead of an
 * explicit schedule call, so it needs no call site of its own anywhere a
 * buffer might be edited.
 */
void lspSyncDebounceTick(void)
{
    LspClient *lsp = lspActiveClient();
    EditorPane *active;
    struct buffer_t *buf;
    long now;
    if (!E.constantes.LSP || !lsp || lsp->state != LSP_READY)
        return;

    active = splitScreenGetActivePane();
    buf = bufferFindById(active->buffer_id);
    if (!buf || buf->type != FILE_BUFF || !buf->b_lsp_open)
        return;

    if (buf->edit_seq == buf->lsp_synced_seq) {
        lsp->sync_debounce_pending = 0;
        return;
    }

    now = monotonic_ms();
    if (!lsp->sync_debounce_pending ||
        lsp->sync_debounce_buffer_id != buf->buffer_id) {
        lsp->sync_debounce_pending = 1;
        lsp->sync_debounce_buffer_id = buf->buffer_id;
        lsp->sync_debounce_deadline_ms = now + LSP_SYNC_DEBOUNCE_MS;
        return;
    }

    if (now < lsp->sync_debounce_deadline_ms)
        return;

    lspDidChange(lsp, buf);
    buf->lsp_synced_seq = buf->edit_seq;
    lsp->sync_debounce_pending = 0;
}

/**
 * @brief Called from editorRunLoop() when the server has written something:
 * drains whatever's available, without waiting, into the incremental
 * parser.
 */
/**
 * @brief Sends what's queued for each language server's stdin, and stops a
 * server that hasn't taken any of it for LSP_WRITE_STALL_MS.
 * @details Writes to a server never wait (os_proc_write()): one that stops
 * reading used to freeze the editor inside write() for good. Called every
 * tick. Only time the editor spends running counts towards the limit, so
 * a Mac waking up from sleep doesn't find every queue "stuck" for hours.
 */
void lspFlushWrites(void)
{
    static long long last_ms = 0;
    const long long now = os_monotonic_ms();
    const long long gap = last_ms ? now - last_ms : 0;
    LspClient *lsp;
    size_t before;
    long after;
    int i;
    last_ms = now;

    for (i = 0; i < E.number_of_lsp_clients; i++)
    {
        lsp = E.lsp_clients[i];
        if (!lsp || !lsp->proc)
            continue;
        before = os_proc_queued(lsp->proc);
        after = before ? os_proc_flush(lsp->proc) : 0;
        if (after <= 0 || (size_t) after < before)
        {
            // Sent (or the pipe is broken, which lspPoll() sees as the
            // server's end), or at least it's reading.
            lsp->write_stall_ms = 0;
            continue;
        }
        if (gap > 1000)
            continue; // the editor itself wasn't running (sleep, a long command)
        lsp->write_stall_ms += gap;
        if (lsp->write_stall_ms < LSP_WRITE_STALL_MS)
            continue;

        logWarn("[lsp] %s stopped reading its input: stopping it", lsp->command);
        editorSetStatusMessage("%s stopped responding and was stopped", lsp->command);
        lsp->write_stall_ms = 0;
        lsp->pending_count = 0;
        // Its output ends with it: lspPoll() then releases it, as after a
        // crash.
        os_proc_kill(lsp->proc);
    }
}

void lspPoll(LspClient *lsp)
{
    char chunk[4096];
    long n;
    if (!lsp || !lsp->proc)
        return;

    while ((n = os_stream_read(os_proc_output(lsp->proc), chunk, sizeof(chunk), 0)) > 0)
        lspFeed(lsp, chunk, (size_t) n);
    if (n < 0)
    {
        // Its output has ended: the server exited (or crashed). Release it,
        // so the main loop stops waiting on a stream that will never
        // produce anything again.
        os_proc_free(lsp->proc);
        lsp->proc = NULL;
        lsp->state = LSP_SHUTDOWN;
        logWarn("[lsp] %s exited", lsp->command);
    }
}

void lspShutdown(LspClient *lsp)
{
    int first_buffer_id;
    struct buffer_t* b;
    cJSON *root;
    char *msg;
    int timeout;
    if (!lsp)
        return;

    if (E.buffers != NULL)
    {
        first_buffer_id = E.buffers->buffer_id;
        b = E.buffers;
        do
        {
            // Only this server's documents: the others stay open on theirs.
            if (b->b_lsp_open && lspClientForBuffer(b) == lsp)
            {
                // Symmetric with the didOpen dedup: only send didClose
                // once every buffer sharing this URI has been accounted
                // for, not once per buffer. Checked before zeroing this
                // buffer's own flag, so whichever buffer is processed
                // last for a given URI is the one that actually closes
                // it, regardless of iteration order.
                if (bufferFindOtherLspOpen(b) == -1)
                    lspDidClose(lsp, b);
                b->b_lsp_open = 0;
            }
            b = b->next;
        } while (b->buffer_id != first_buffer_id);
    }

    if (lsp->state == LSP_READY)
    {
        root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "jsonrpc", "2.0");
        cJSON_AddNumberToObject(root, "id", lsp->next_id++);
        cJSON_AddStringToObject(root, "method", "shutdown");

        msg = cJSON_PrintUnformatted(root);
        lsp_send(lsp, msg);
        gfree(msg);
        cJSON_Delete(root);

        lsp->state = LSP_SHUTTING_DOWN;

        timeout = 1000;
        while (lsp->state == LSP_SHUTTING_DOWN && timeout > 0 && lsp->proc)
        {
            os_proc_flush(lsp->proc);
            os_sleep_ms(10);
            timeout -= 10;
            lspPoll(lsp);
        }

        root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "jsonrpc", "2.0");
        cJSON_AddStringToObject(root, "method", "exit");

        msg = cJSON_PrintUnformatted(root);
        lsp_send(lsp, msg);
        gfree(msg);
        cJSON_Delete(root);
    }

    lsp->state = LSP_SHUTDOWN;

    // Only ever reached from lspCleanup() at exit, after the main loop —
    // never while lspFeed() is parsing this buffer — so it's safe to free.
    jsonRpcStreamFree(&lsp->recv);
    lsp_free_diag_cache();
    if (g_code_actions_client == lsp)
    {
        cJSON_Delete(g_code_actions);
        g_code_actions = NULL;
        g_code_actions_client = NULL;
    }
    if (lsp->proc)
    {
        // It was just told to exit: give it 100ms to do so on its own;
        // os_proc_free() kills it if it's still running.
        os_proc_wait(lsp->proc, 100, NULL);
        os_proc_free(lsp->proc);
        lsp->proc = NULL;
    }
}

void lspCleanup(LspClient *lsp)
{
    if (!lsp)
        return;
    lspShutdown(lsp);
    lspCompileForget(lsp);
    gfree(lsp);
}
