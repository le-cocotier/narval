/**
 * @file lsp_symbols.c
 * @brief The structure of a document: symbols, inlay hints, struct layout and the call hierarchy
 * @details Document and workspace symbols (outline, sticky scroll, breadcrumbs), the inlay hints and symbols
 * kept fresh in the background, and the requests that wait for their answer: macro expansion, struct
 * layout and incoming calls.
 */

#include "lsp/completion.h"
#include "buffer/fold.h"
#include "lsp/lsp_internal.h"
#include "base/define.h"
#include "core/editor_op.h"
#include "base/galloc.h"
#include "lsp/lsp_ui.h"
#include "base/project_files.h"
#include "project/project_search.h"
#include "ui/split_screen.h"
#include "base/utils.h"
#include "base/cJSON.h"
#include "core/data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern EditorConfig E;

// ─── Symbols: the outline and symbol search ─────────────────────────────────

/**
 * @brief Lower-case name of an LSP SymbolKind ("function", "struct", ...),
 * or "symbol" for one this table doesn't know.
 */
const char *lspSymbolKindName(const int kind)
{
    static const char *const names[] = {
        "symbol", "file", "module", "namespace", "package", "class", "method",
        "property", "field", "constructor", "enum", "interface", "function",
        "variable", "constant", "string", "number", "boolean", "array",
        "object", "key", "null", "enum member", "struct", "event", "operator",
        "type parameter"};
    if (kind < 1 || kind >= (int) (sizeof(names) / sizeof(names[0])))
        return names[0];
    return names[kind];
}

/**
 * @brief The 0-based line/character a range starts at.
 * @return 1 when `range` has a well-formed start, else 0.
 */
static int lsp_range_start(const cJSON *range, int *line, int *col)
{
    return range && lspReadPosition(cJSON_GetObjectItem(range, "start"), line, col);
}

/**
 * @brief Appends one symbol to (*out, *count, *cap), growing it as needed.
 * The strings are copied. @return 0 when out of memory, else 1.
 */
static int lsp_push_symbol(LspSymbol **out, int *count, int *cap, const char *name,
                           const char *detail, const int kind, const int depth,
                           const char *path, const int line, const int col,
                           const cJSON *range)
{
    int end_col;
    LspSymbol *grown;
    LspSymbol *s;
    if (*count == *cap)
    {
        *cap = *cap ? *cap * 2 : 32;
        grown = grealloc(*out, (size_t) *cap * sizeof(LspSymbol));
        if (!grown)
            return 0;
        *out = grown;
    }
    s = &(*out)[*count];
    s->name = utilStrdup(name);
    s->detail = (detail && detail[0]) ? utilStrdup(detail) : NULL;
    s->path = path ? utilStrdup(path) : NULL;
    s->kind = kind;
    s->depth = depth;
    s->line = line;
    s->col = col;
    if (!lsp_range_start(range, &s->start_line, &end_col))
        s->start_line = line;
    if (!range || !lspReadPosition(cJSON_GetObjectItem(range, "end"), &s->end_line, &end_col))
        s->end_line = line;
    (*count)++;
    return s->name != NULL;
}

/**
 * @brief Flattens a DocumentSymbol tree (what clangd sends, since the
 * client says hierarchicalDocumentSymbolSupport) depth first, so a struct
 * comes right before its fields. Lands on selectionRange — the name —
 * rather than range, which starts at the doc comment above it.
 */
static int lsp_flatten_document_symbols(const cJSON *array, const int depth, LspSymbol **out,
                                        int *count, int *cap)
{
    const cJSON *sym;
    const cJSON *name;
    const cJSON *detail;
    const cJSON *kind;
    int line;
    int col;
    cJSON_ArrayForEach(sym, array)
    {
        name = cJSON_GetObjectItem(sym, "name");
        detail = cJSON_GetObjectItem(sym, "detail");
        kind = cJSON_GetObjectItem(sym, "kind");
        if (!cJSON_IsString(name) ||
            (!lsp_range_start(cJSON_GetObjectItem(sym, "selectionRange"), &line, &col) &&
             !lsp_range_start(cJSON_GetObjectItem(sym, "range"), &line, &col)))
            continue;
        if (!lsp_push_symbol(out, count, cap, name->valuestring,
                             cJSON_IsString(detail) ? detail->valuestring : NULL,
                             cJSON_IsNumber(kind) ? kind->valueint : 0, depth, NULL, line, col,
                             cJSON_GetObjectItem(sym, "range")))
            return 0;
        if (!lsp_flatten_document_symbols(cJSON_GetObjectItem(sym, "children"), depth + 1, out,
                                          count, cap))
            return 0;
    }
    return 1;
}

int lspParseSymbols(const char *message_json, LspSymbol **out)
{
    cJSON *root;
    const cJSON *result;
    const cJSON *sym;
    const cJSON *name;
    const cJSON *kind;
    const cJSON *container;
    const cJSON *location;
    const cJSON *uri;
    char path[PATH_MAX];
    int count = 0;
    int cap = 0;
    int ok = 1;
    int line;
    int col;
    *out = NULL;
    root = lspMessageParse(message_json);
    if (!root)
        return -1;
    result = cJSON_GetObjectItem(root, "result");
    if (!cJSON_IsArray(result))
    {
        // An error, or a server without the request: not "no symbols".
        count = cJSON_IsNull(result) ? 0 : -1;
        lspMessageFree(root);
        return count;
    }

    sym = cJSON_GetArrayItem(result, 0);
    if (sym && cJSON_GetObjectItem(sym, "location") == NULL)
        ok = lsp_flatten_document_symbols(result, 0, out, &count, &cap);
    else
    {
        // SymbolInformation[]: flat, each with its own location — what
        // workspace/symbol always sends, and documentSymbol from servers
        // without the hierarchical form.
        cJSON_ArrayForEach(sym, result)
        {
            name = cJSON_GetObjectItem(sym, "name");
            kind = cJSON_GetObjectItem(sym, "kind");
            container = cJSON_GetObjectItem(sym, "containerName");
            location = cJSON_GetObjectItem(sym, "location");
            uri = cJSON_GetObjectItem(location, "uri");
            if (!cJSON_IsString(name) || !cJSON_IsString(uri) ||
                !lspUriToPath(uri->valuestring, path, sizeof(path)) ||
                !lsp_range_start(cJSON_GetObjectItem(location, "range"), &line, &col))
                continue;
            ok = lsp_push_symbol(out, &count, &cap, name->valuestring,
                                 cJSON_IsString(container) ? container->valuestring : NULL,
                                 cJSON_IsNumber(kind) ? kind->valueint : 0, 0, path, line, col,
                                 cJSON_GetObjectItem(location, "range"));
            if (!ok)
                break;
        }
    }
    lspMessageFree(root);
    if (!ok)
    {
        lspFreeSymbols(*out, count);
        *out = NULL;
        return -1;
    }
    return count;
}

// The symbols' columns, in the server's units, as character indexes: of
// `buf`'s rows, or of each symbol's own file.
static void lsp_symbol_columns(const LspClient *lsp, const struct buffer_t *buf,
                               LspSymbol *symbols, const int count)
{
    int i;
    for (i = 0; i < count; i++)
    {
        if (symbols[i].path)
            symbols[i].col = lspFileColumn(lsp, symbols[i].path, symbols[i].line, symbols[i].col);
        else if (buf)
            symbols[i].col = lspBufferColumn(lsp, buf, symbols[i].line, symbols[i].col);
    }
}

void lspFreeSymbols(LspSymbol *symbols, const int count)
{
    int i;
    for (i = 0; i < count; i++)
    {
        gfree(symbols[i].name);
        gfree(symbols[i].detail);
        gfree(symbols[i].path);
    }
    gfree(symbols);
}

// Where lsp_on_document_symbol_response() leaves its answer for
// lspRequestDocumentSymbols(), which waits for it. A reply that arrives
// after the wait gave up finds g_doc_symbols_waiting at 0 and is dropped.
static int g_doc_symbols_waiting = 0;

static LspSymbol *g_doc_symbols = NULL;

static int g_doc_symbols_count = -1;

static void lsp_on_document_symbol_response(LspClient *lsp, const char *result_json)
{
    (void) lsp;
    if (!g_doc_symbols_waiting)
        return;
    g_doc_symbols_count = lspParseSymbols(result_json, &g_doc_symbols);
}

static void lsp_on_workspace_symbol_response(LspClient *lsp, const char *result_json)
{
    LspSymbol *symbols;
    SearchLocation *locs;
    char **texts;
    char title[64];
    char text[512];
    int n;
    int i;
    n = lspParseSymbols(result_json, &symbols);
    if (n <= 0)
    {
        editorSetStatusMessage(n < 0 ? "Symbol search failed" : "No symbols found");
        return;
    }
    lsp_symbol_columns(lsp, NULL, symbols, n);

    locs = gcalloc((size_t) n, sizeof(SearchLocation));
    texts = gcalloc((size_t) n, sizeof(char *));
    if (!locs || !texts)
    {
        gfree(locs);
        gfree(texts);
        lspFreeSymbols(symbols, n);
        return;
    }
    for (i = 0; i < n; i++)
    {
        if (symbols[i].detail)
            snprintf(text, sizeof(text), "%s %s (in %s)", lspSymbolKindName(symbols[i].kind),
                     symbols[i].name, symbols[i].detail);
        else
            snprintf(text, sizeof(text), "%s %s", lspSymbolKindName(symbols[i].kind),
                     symbols[i].name);
        texts[i] = utilStrdup(text);
        locs[i].abs_path = symbols[i].path;
        locs[i].line = symbols[i].line + 1;
        locs[i].col = symbols[i].col;
        locs[i].text = texts[i] ? texts[i] : symbols[i].name;
    }

    snprintf(title, sizeof(title), "%d symbol%s", n, n == 1 ? "" : "s");
    projectSearchShowLocations(title, locs, n);
    editorSetStatusMessage("%s - ENTER to jump", title);

    for (i = 0; i < n; i++)
        gfree(texts[i]);
    gfree(texts);
    gfree(locs);
    lspFreeSymbols(symbols, n);
}

int lspRequestDocumentSymbols(LspClient *lsp, struct buffer_t *buf, LspSymbol **out)
{
    char uri[PATH_MAX + 8];
    int req_id;
    int count;
    cJSON* req;
    cJSON* params;
    cJSON* textDoc;
    char* msg;
    *out = NULL;
    if (!lsp || lsp->state != LSP_READY || !buf)
        return -1;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return -1;

    // The outline lists rows of the buffer as it is now, not as the server
    // last saw it.
    lsp_sync_if_dirty(lsp, buf);

    req_id = lsp->next_id++;

    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "textDocument/documentSymbol");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);
    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    g_doc_symbols = NULL;
    g_doc_symbols_count = -1;
    g_doc_symbols_waiting = 1;
    lsp_track_pending(lsp, req_id, lsp_on_document_symbol_response);
    lspAwaitResponse(lsp, req_id, 2000);
    g_doc_symbols_waiting = 0;

    *out = g_doc_symbols;
    count = g_doc_symbols_count;
    g_doc_symbols = NULL;
    g_doc_symbols_count = -1;
    lsp_symbol_columns(lsp, buf, *out, count);

    gfree(msg);
    cJSON_Delete(req);
    return count;
}

void lspRequestWorkspaceSymbols(LspClient *lsp, const char *query)
{
    int req_id;
    cJSON* req;
    cJSON* params;
    char* msg;
    if (!lsp || lsp->state != LSP_READY || !query)
        return;

    req_id = lsp->next_id++;

    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "workspace/symbol");

    params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "query", query);
    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_track_pending(lsp, req_id, lsp_on_workspace_symbol_response);

    gfree(msg);
    cJSON_Delete(req);
}

// ─── Decorations: symbols and inlay hints, kept fresh in the background ─────
//
// Sticky scroll, breadcrumbs and inlay hints are drawn every frame, so they
// can't wait on the server. lspDecorationsTick() asks for them once the
// server has caught up with the latest edit of a shown buffer, and the
// answers replace the buffer's copies when they arrive.

typedef struct {
    const LspClient *lsp;
    int request_id;
    int buffer_id;
    int first, last; // an inlay hints request's rows
} DecorRequest;

// Past this many rows, a buffer's symbols are asked again only once its
// edits are saved (lsp_refresh_decorations()).
#define LSP_SYMBOLS_BIG_FILE_ROWS 20000

// In flight: at most a symbols and a hints request per shown buffer.
#define DECOR_MAX_REQUESTS 16

static DecorRequest g_decor_requests[DECOR_MAX_REQUESTS];

/**
 * @brief The buffer a decorations answer is for, taking its request off
 * the in-flight list. NULL when the buffer has been killed meanwhile.
 */
static struct buffer_t *lsp_decor_take(const LspClient *lsp, const char *message_json,
                                       int *first, int *last)
{
    const int id = lsp_message_id(message_json);
    int i;
    int buffer_id;
    for (i = 0; i < DECOR_MAX_REQUESTS; i++)
    {
        if (g_decor_requests[i].lsp == lsp && g_decor_requests[i].request_id == id)
        {
            buffer_id = g_decor_requests[i].buffer_id;
            if (first)
                *first = g_decor_requests[i].first;
            if (last)
                *last = g_decor_requests[i].last;
            g_decor_requests[i].lsp = NULL;
            return bufferFindById(buffer_id);
        }
    }
    return NULL;
}

static int lsp_decor_in_flight(const LspClient *lsp, const int buffer_id)
{
    int i;
    for (i = 0; i < DECOR_MAX_REQUESTS; i++)
        if (g_decor_requests[i].lsp == lsp && g_decor_requests[i].buffer_id == buffer_id)
            return 1;
    return 0;
}

static void lsp_decor_track(LspClient *lsp, const int request_id, const int buffer_id,
                            const int first, const int last,
                            void (*callback)(LspClient *, const char *))
{
    int i;
    for (i = 0; i < DECOR_MAX_REQUESTS; i++)
    {
        if (!g_decor_requests[i].lsp)
        {
            g_decor_requests[i].lsp = lsp;
            g_decor_requests[i].request_id = request_id;
            g_decor_requests[i].buffer_id = buffer_id;
            g_decor_requests[i].first = first;
            g_decor_requests[i].last = last;
            lsp_track_pending(lsp, request_id, callback);
            return;
        }
    }
    // Full (a server that stopped answering): the reply, if it ever
    // comes, finds no buffer and is dropped.
    lsp_track_pending(lsp, request_id, callback);
}

static void lsp_on_decor_symbols_response(LspClient *lsp, const char *result_json)
{
    struct buffer_t *buf = lsp_decor_take(lsp, result_json, NULL, NULL);
    LspSymbol *symbols;
    int n;
    if (!buf)
        return;
    n = lspParseSymbols(result_json, &symbols);
    if (n < 0)
        return; // keep what we had
    lsp_symbol_columns(lsp, buf, symbols, n);
    lspFreeSymbols(buf->lsp_symbols, buf->lsp_symbols_count);
    buf->lsp_symbols = symbols;
    buf->lsp_symbols_count = n;
    lspUiIndexScopes(buf);
}

static int lsp_hint_cmp(const void *a, const void *b)
{
    const LspInlayHint *x = a;
    const LspInlayHint *y = b;
    if (x->line != y->line)
        return x->line < y->line ? -1 : 1;
    return (x->col > y->col) - (x->col < y->col);
}

int lspParseInlayHints(const char *message_json, LspInlayHint **out)
{
    cJSON *root;
    const cJSON *result;
    const cJSON *hint;
    const cJSON *label;
    const cJSON *part;
    const cJSON *value;
    LspInlayHint *hints;
    char text[128];
    size_t len;
    int count = 0;
    int line;
    int col;
    *out = NULL;
    root = lspMessageParse(message_json);
    if (!root)
        return -1;
    result = cJSON_GetObjectItem(root, "result");
    if (!cJSON_IsArray(result))
    {
        count = cJSON_IsNull(result) ? 0 : -1;
        lspMessageFree(root);
        return count;
    }
    hints = gcalloc((size_t) cJSON_GetArraySize(result) + 1, sizeof(LspInlayHint));
    if (!hints)
    {
        lspMessageFree(root);
        return -1;
    }
    cJSON_ArrayForEach(hint, result)
    {
        if (!lspReadPosition(cJSON_GetObjectItem(hint, "position"), &line, &col))
            continue;
        // The label is a string, or parts (each its own "value") to join.
        text[0] = '\0';
        if (cJSON_IsTrue(cJSON_GetObjectItem(hint, "paddingLeft")))
            strcat(text, " ");
        label = cJSON_GetObjectItem(hint, "label");
        if (cJSON_IsString(label))
            strncat(text, label->valuestring, sizeof(text) - strlen(text) - 2);
        else
            cJSON_ArrayForEach(part, label)
            {
                value = cJSON_GetObjectItem(part, "value");
                if (cJSON_IsString(value))
                    strncat(text, value->valuestring, sizeof(text) - strlen(text) - 2);
            }
        // Control characters would break the frame; keep the line flat.
        for (len = 0; text[len]; len++)
            if ((unsigned char) text[len] < 0x20)
                text[len] = ' ';
        if (cJSON_IsTrue(cJSON_GetObjectItem(hint, "paddingRight")))
            strcat(text, " ");
        if (text[0] == '\0')
            continue;
        hints[count].line = line;
        hints[count].col = col;
        hints[count].label = utilStrdup(text);
        if (hints[count].label)
            count++;
    }
    lspMessageFree(root);
    qsort(hints, (size_t) count, sizeof(LspInlayHint), lsp_hint_cmp);
    *out = hints;
    return count;
}

void lspFreeInlayHints(LspInlayHint *hints, const int count)
{
    int i;
    for (i = 0; i < count; i++)
        gfree(hints[i].label);
    gfree(hints);
}

static void lsp_on_inlay_hint_response(LspClient *lsp, const char *result_json)
{
    int first = 0;
    int last = 0;
    struct buffer_t *buf = lsp_decor_take(lsp, result_json, &first, &last);
    LspInlayHint *hints;
    int n;
    int i;
    if (!buf)
        return;
    n = lspParseInlayHints(result_json, &hints);
    if (n < 0)
        return;
    for (i = 0; i < n; i++)
        hints[i].col = lspBufferColumn(lsp, buf, hints[i].line, hints[i].col);
    lspFreeInlayHints(buf->lsp_hints, buf->lsp_hints_count);
    buf->lsp_hints = hints;
    buf->lsp_hints_count = n;
    buf->lsp_hints_first = first;
    buf->lsp_hints_last = last;
}

/**
 * @brief Sends `method` for `buf` with just its textDocument (plus, for
 * inlay hints, the range: the rows [first, last)).
 */
static void lsp_send_decor_request(LspClient *lsp, struct buffer_t *buf, const char *uri,
                                   const char *method, const int first, const int last,
                                   void (*callback)(LspClient *, const char *))
{
    const int req_id = lsp->next_id++;
    cJSON *req = cJSON_CreateObject();
    cJSON *params = cJSON_CreateObject();
    cJSON *textDoc = cJSON_CreateObject();
    cJSON *range;
    cJSON *pos;
    char *msg;

    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", method);
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);
    if (!strcmp(method, "textDocument/inlayHint"))
    {
        range = cJSON_CreateObject();
        pos = cJSON_CreateObject();
        cJSON_AddNumberToObject(pos, "line", first);
        cJSON_AddNumberToObject(pos, "character", 0);
        cJSON_AddItemToObject(range, "start", pos);
        pos = cJSON_CreateObject();
        cJSON_AddNumberToObject(pos, "line", last);
        cJSON_AddNumberToObject(pos, "character", 0);
        cJSON_AddItemToObject(range, "end", pos);
        cJSON_AddItemToObject(params, "range", range);
    }
    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_decor_track(lsp, req_id, buf->buffer_id, first, last, callback);
    gfree(msg);
    cJSON_Delete(req);
}

/**
 * @brief The rows inlay hints are wanted for in `buf`: what the panes
 * showing it show, and a margin of two screens each way, so that scrolling
 * a page doesn't wait for the server. 0 when no pane shows it.
 */
static int lsp_hint_rows(const struct buffer_t *buf, int *first, int *last)
{
    const ScreenLayout *layout = splitScreenGetLayout();
    const EditorPane *pane;
    int margin;
    int found = 0;
    int i;
    for (i = 0; i < layout->num_panes; i++)
    {
        pane = &layout->panes[i];
        if (pane->buffer_id != buf->buffer_id)
            continue;
        margin = pane->height * 2 > 50 ? pane->height * 2 : 50;
        if (!found || pane->y_offset - margin < *first)
            *first = pane->y_offset - margin;
        if (!found || foldViewBottom(buf, pane->y_offset, pane->height) + margin > *last)
            *last = foldViewBottom(buf, pane->y_offset, pane->height) + margin;
        found = 1;
    }
    if (!found)
        return 0;
    if (*first < 0)
        *first = 0;
    if (*last > buf->numrows)
        *last = buf->numrows;
    return 1;
}

/**
 * @brief Whether the hints `buf` has cover what its panes show now.
 */
static int lsp_hints_cover_view(const struct buffer_t *buf)
{
    const ScreenLayout *layout = splitScreenGetLayout();
    const EditorPane *pane;
    int bottom;
    int i;
    for (i = 0; i < layout->num_panes; i++)
    {
        pane = &layout->panes[i];
        if (pane->buffer_id != buf->buffer_id)
            continue;
        bottom = foldViewBottom(buf, pane->y_offset, pane->height);
        if (bottom > buf->numrows)
            bottom = buf->numrows;
        if (pane->y_offset < buf->lsp_hints_first || bottom > buf->lsp_hints_last)
            return 0;
    }
    return 1;
}

static void lsp_refresh_decorations(struct buffer_t *buf)
{
    LspClient *lsp;
    char uri[PATH_MAX + 8];
    int symbols;
    int hints;
    int first = 0;
    int last = 0;
    if (!buf || buf->type != FILE_BUFF || !buf->b_lsp_open)
        return;
    // Only once the server has the latest text: asking earlier would get
    // positions for an older version of the rows.
    if (buf->edit_seq != buf->lsp_synced_seq)
        return;
    // Symbols are the whole file's, asked again after an edit; in a very big
    // file, only once it is saved (a 74k-line device header's are 6 MB,
    // a third of a second to take in at each pause in typing). Hints are
    // the shown rows', asked again after an edit or once the view leaves
    // the rows they cover.
    symbols = (E.constantes.STICKY_SCROLL || E.constantes.BREADCRUMBS) &&
              buf->lsp_decor_seq != buf->edit_seq + 1 &&
              !(buf->numrows > LSP_SYMBOLS_BIG_FILE_ROWS && buf->dirty && buf->lsp_symbols);
    hints = E.constantes.INLAY_HINTS &&
            (buf->lsp_hints_seq != buf->edit_seq + 1 || !lsp_hints_cover_view(buf)) &&
            lsp_hint_rows(buf, &first, &last);
    if (!symbols && !hints)
        return;
    lsp = lspClientForBuffer(buf);
    if (!lsp || lsp->state != LSP_READY || lsp_decor_in_flight(lsp, buf->buffer_id))
        return;
    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    if (symbols)
    {
        buf->lsp_decor_seq = buf->edit_seq + 1;
        lsp_send_decor_request(lsp, buf, uri, "textDocument/documentSymbol", 0, 0,
                               lsp_on_decor_symbols_response);
    }
    if (hints && lsp->inlay_hints)
    {
        buf->lsp_hints_seq = buf->edit_seq + 1;
        // Until the answer comes, the view counts as covered: a scroll
        // meanwhile doesn't send another request for nearly the same rows.
        buf->lsp_hints_first = first;
        buf->lsp_hints_last = last;
        lsp_send_decor_request(lsp, buf, uri, "textDocument/inlayHint", first, last,
                               lsp_on_inlay_hint_response);
    }
}

void lspDecorationsTick(void)
{
    const ScreenLayout *layout;
    int i;
    if (!E.constantes.LSP)
        return;
    layout = splitScreenGetLayout();
    for (i = 0; i < layout->num_panes; i++)
        lsp_refresh_decorations(bufferFindById(layout->panes[i].buffer_id));
}

// ─── Synchronous requests: macro expansion, struct layout, callers ──────────
//
// Commands that need an answer before they can show anything send their
// request through lsp_request_sync(), which waits for it (like formatting
// and rename do) and hands back the parsed reply.

static int g_sync_waiting = 0;

static char *g_sync_reply = NULL;

static void lsp_on_sync_response(LspClient *lsp, const char *result_json)
{
    (void) lsp;
    if (!g_sync_waiting)
        return; // the wait gave up on it
    gfree(g_sync_reply);
    g_sync_reply = utilStrdup(result_json);
}

/**
 * @brief Sends `method` with `params` (taken over) and waits up to
 * timeout_ms for the reply.
 * @return Its "result", detached from the reply (cJSON_Delete it), or NULL
 * on a timeout, an error or a null result.
 */
static cJSON *lsp_request_sync(LspClient *lsp, const char *method, cJSON *params,
                               const int timeout_ms)
{
    const int req_id = lsp->next_id++;
    cJSON *req = cJSON_CreateObject();
    cJSON *root;
    cJSON *result = NULL;
    char *msg;

    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", method);
    cJSON_AddItemToObject(req, "params", params);
    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    gfree(msg);
    cJSON_Delete(req);

    g_sync_waiting = 1;
    lsp_track_pending(lsp, req_id, lsp_on_sync_response);
    lspAwaitResponse(lsp, req_id, timeout_ms);
    g_sync_waiting = 0;

    if (g_sync_reply)
    {
        root = cJSON_Parse(g_sync_reply);
        result = root ? cJSON_DetachItemFromObject(root, "result") : NULL;
        if (result && cJSON_IsNull(result))
        {
            cJSON_Delete(result);
            result = NULL;
        }
        lspMessageFree(root);
        gfree(g_sync_reply);
        g_sync_reply = NULL;
    }
    return result;
}

static cJSON *lsp_position_params(const LspClient *lsp, const struct buffer_t *buf,
                                  const char *uri, const int line, const int col)
{
    cJSON *params = cJSON_CreateObject();
    cJSON *textDoc = cJSON_CreateObject();
    cJSON *position = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);
    cJSON_AddNumberToObject(position, "line", line);
    cJSON_AddNumberToObject(position, "character", lspServerColumn(lsp, buf, line, col));
    cJSON_AddItemToObject(params, "position", position);
    return params;
}

/**
 * @brief The plain text of the server's hover for (line, col) of `buf`,
 * galloc'd, or NULL.
 */
static char *lsp_hover_text_sync(LspClient *lsp, struct buffer_t *buf, const int line,
                                 const int col)
{
    char uri[PATH_MAX + 8];
    cJSON *result;
    const char *text;
    char *out;
    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return NULL;
    result = lsp_request_sync(lsp, "textDocument/hover", lsp_position_params(lsp, buf, uri, line, col), 1500);
    text = result ? lsp_hover_contents_text(cJSON_GetObjectItem(result, "contents")) : NULL;
    out = (text && text[0]) ? utilStrdup(text) : NULL;
    cJSON_Delete(result);
    return out;
}

/**
 * @brief Appends `text` to `ab`, cut into lines of at most `width` bytes —
 * at a space when there's one in the second half of the line — so a long
 * one-line macro expansion stays readable in the popup.
 */
static void lsp_append_wrapped(struct abuf *ab, const char *text, const int len, const int width)
{
    int start = 0;
    int cut;
    int i;
    while (len - start > width)
    {
        cut = start + width;
        for (i = cut; i > start + width / 2; i--)
            if (text[i] == ' ')
            {
                cut = i;
                break;
            }
        // Never inside a UTF-8 sequence.
        while (cut > start + 1 && ((unsigned char) text[cut] & 0xC0) == 0x80)
            cut--;
        abAppend(ab, text + start, cut - start);
        abAppend(ab, "\n  ", 3);
        start = cut;
        while (start < len && text[start] == ' ')
            start++;
    }
    abAppend(ab, text + start, len - start);
}

void lspShowMacroExpansion(LspClient *lsp, struct buffer_t *buf)
{
    struct abuf ab = ABUF_INIT;
    char *hover;
    const char *p;
    const char *eol;
    int width;
    int x;
    int y;
    if (!lsp || lsp->state != LSP_READY || !buf)
        return;
    lsp_sync_if_dirty(lsp, buf);
    hover = lsp_hover_text_sync(lsp, buf, buf->y, buf->x);
    // clangd: "macro NAME\n\n#define ...\n\n// Expands to\n<expansion>".
    if (!hover || strncmp(hover, "macro ", 6) != 0)
    {
        editorSetStatusMessage("No macro under the cursor");
        gfree(hover);
        return;
    }

    width = E.screencols - 10;
    if (width > LSP_INFO_LINE_W - 8)
        width = LSP_INFO_LINE_W - 8;
    if (width < 20)
        width = 20;
    for (p = hover; *p; p = eol + 1)
    {
        eol = strchr(p, '\n');
        if (!eol)
            eol = p + strlen(p);
        if (eol - p == 13 && strncmp(p, "// Expands to", 13) == 0)
            abAppend(&ab, "Expands to:", 11);
        else
            lsp_append_wrapped(&ab, p, (int) (eol - p), width);
        abAppend(&ab, "\n", 1);
        if (!*eol)
            break;
    }
    abAppend(&ab, "", 1); // terminator
    lsp_cursor_screen_pos(&x, &y);
    lspUiSetInfo(&E.lsp_info, LSP_INFO_HOVER, ab.b, x, y);
    abFree(&ab);
    gfree(hover);
}

// ─── Struct layout ──────────────────────────────────────────────────────────

/**
 * @brief The text after `key` on its line of `hover`, up to `stop` (or the
 * end of the line), into out; 0 when `key` isn't there.
 */
static int lsp_hover_field(const char *hover, const char *key, const char *stop, char *out,
                           const size_t size)
{
    const char *p = strstr(hover, key);
    size_t n;
    const char *s;
    if (!p)
        return 0;
    p += strlen(key);
    n = strcspn(p, "\r\n");
    if (stop && (s = strstr(p, stop)) != NULL && (size_t) (s - p) < n)
        n = (size_t) (s - p);
    if (n >= size)
        n = size - 1;
    memcpy(out, p, n);
    out[n] = '\0';
    return 1;
}

/** @brief The N of "(+N bytes padding)" in a hover, else 0. */
static int lsp_hover_padding(const char *hover)
{
    const char *p = strstr(hover, "(+");
    return (p && strstr(p, "padding")) ? atoi(p + 2) : 0;
}

/**
 * @brief Adds (or extends, for "int x, y;") the note shown after `line`.
 */
static void lsp_layout_note(struct buffer_t *buf, int *cap, const int line, const char *text)
{
    LspInlayHint *grown;
    LspInlayHint *last = buf->lsp_layout_count ? &buf->lsp_layout[buf->lsp_layout_count - 1] : NULL;
    char *joined;
    size_t len;
    if (last && last->line == line)
    {
        len = strlen(last->label) + strlen(text) + 3;
        joined = galloc(len);
        if (!joined)
            return;
        snprintf(joined, len, "%s; %s", last->label, text);
        gfree(last->label);
        last->label = joined;
        return;
    }
    if (buf->lsp_layout_count == *cap)
    {
        *cap = *cap ? *cap * 2 : 16;
        grown = grealloc(buf->lsp_layout, (size_t) *cap * sizeof(LspInlayHint));
        if (!grown)
            return;
        buf->lsp_layout = grown;
    }
    buf->lsp_layout[buf->lsp_layout_count].line = line;
    buf->lsp_layout[buf->lsp_layout_count].col = 0;
    buf->lsp_layout[buf->lsp_layout_count].label = utilStrdup(text);
    if (buf->lsp_layout[buf->lsp_layout_count].label)
        buf->lsp_layout_count++;
}

void lspClearStructLayout(struct buffer_t *buf)
{
    lspFreeInlayHints(buf->lsp_layout, buf->lsp_layout_count);
    buf->lsp_layout = NULL;
    buf->lsp_layout_count = 0;
    buf->lsp_layout_seq = 0;
}

void lspToggleStructLayout(LspClient *lsp, struct buffer_t *buf)
{
    LspSymbol *symbols;
    int n;
    int i;
    int s = -1;
    int cap = 0;
    int padding = 0;
    int header_line;
    char *hover;
    char offset[64];
    char size[96];
    char note[192];
    if (!lsp || lsp->state != LSP_READY || !buf)
        return;

    // Shown and still current: the same command hides it.
    if (buf->lsp_layout_count > 0 && buf->lsp_layout_seq == buf->edit_seq + 1)
    {
        lspClearStructLayout(buf);
        editorSetStatusMessage("Struct layout hidden");
        return;
    }
    lspClearStructLayout(buf);

    n = lspRequestDocumentSymbols(lsp, buf, &symbols);
    // The innermost struct (clangd calls a C struct a "class") around the cursor.
    for (i = 0; i < n; i++)
        if ((symbols[i].kind == 23 || symbols[i].kind == 5) &&
            symbols[i].start_line <= buf->y && buf->y <= symbols[i].end_line)
            s = i;
    if (s < 0)
    {
        editorSetStatusMessage("No struct around the cursor");
        if (n > 0)
            lspFreeSymbols(symbols, n);
        return;
    }

    // Its fields: the symbols right after it, one level deeper.
    for (i = s + 1; i < n && symbols[i].depth > symbols[s].depth && i - s <= 256; i++)
    {
        if (symbols[i].depth != symbols[s].depth + 1 || symbols[i].kind != 8)
            continue;
        hover = lsp_hover_text_sync(lsp, buf, symbols[i].line, symbols[i].col);
        if (hover && lsp_hover_field(hover, "Offset: ", NULL, offset, sizeof(offset)) &&
            lsp_hover_field(hover, "Size: ", ", alignment", size, sizeof(size)))
        {
            snprintf(note, sizeof(note), "+%s, %s", offset, size);
            lsp_layout_note(buf, &cap, symbols[i].line, note);
            padding += lsp_hover_padding(hover);
        }
        gfree(hover);
    }

    // The struct's own size, on the line of its name.
    header_line = symbols[s].line;
    hover = lsp_hover_text_sync(lsp, buf, symbols[s].line, symbols[s].col);
    if (hover && lsp_hover_field(hover, "Size: ", NULL, size, sizeof(size)))
    {
        if (padding > 0)
            snprintf(note, sizeof(note), "%s, %d byte%s of padding", size, padding,
                     padding == 1 ? "" : "s");
        else
            snprintf(note, sizeof(note), "%s, no padding", size);
        // Before the fields' notes: they're kept in line order.
        lsp_layout_note(buf, &cap, header_line, note);
        if (buf->lsp_layout_count > 1)
        {
            LspInlayHint header = buf->lsp_layout[buf->lsp_layout_count - 1];
            memmove(&buf->lsp_layout[1], &buf->lsp_layout[0],
                    (size_t) (buf->lsp_layout_count - 1) * sizeof(LspInlayHint));
            buf->lsp_layout[0] = header;
        }
    }
    gfree(hover);

    if (buf->lsp_layout_count == 0)
        editorSetStatusMessage("The server gave no layout for %s", symbols[s].name);
    else
    {
        buf->lsp_layout_seq = buf->edit_seq + 1;
        editorSetStatusMessage("Layout of %s - run again (or edit) to hide it", symbols[s].name);
    }
    lspFreeSymbols(symbols, n);
}

// ─── Call hierarchy ─────────────────────────────────────────────────────────

typedef struct {
    LspCallNode *nodes;
    int count;
    int cap;
} CallTree;

static void lsp_call_push(CallTree *tree, const char *label, const char *path, const int line,
                          const int col)
{
    LspCallNode *grown;
    if (tree->count == tree->cap)
    {
        tree->cap = tree->cap ? tree->cap * 2 : 32;
        grown = grealloc(tree->nodes, (size_t) tree->cap * sizeof(LspCallNode));
        if (!grown)
            return;
        tree->nodes = grown;
    }
    tree->nodes[tree->count].label = utilStrdup(label);
    tree->nodes[tree->count].path = utilStrdup(path);
    tree->nodes[tree->count].line = line;
    tree->nodes[tree->count].col = col;
    if (tree->nodes[tree->count].label && tree->nodes[tree->count].path)
        tree->count++;
    else
    {
        gfree(tree->nodes[tree->count].label);
        gfree(tree->nodes[tree->count].path);
    }
}

static const char *lsp_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/**
 * @brief Adds the callers of `item` (a CallHierarchyItem), each followed
 * by its own callers, down to max_depth. A caller already on the path to
 * the root is a recursion: listed, not followed.
 */
static void lsp_collect_callers(LspClient *lsp, const cJSON *item, const int depth,
                                const int max_depth, const char **ancestors, CallTree *tree)
{
    cJSON *params;
    cJSON *calls;
    const cJSON *call;
    const cJSON *from;
    const cJSON *name;
    const cJSON *uri;
    int line;
    int col;
    int recursive;
    int i;
    char path[PATH_MAX];
    char label[384];

    params = cJSON_CreateObject();
    cJSON_AddItemToObject(params, "item", cJSON_Duplicate(item, 1));
    calls = lsp_request_sync(lsp, "callHierarchy/incomingCalls", params, 3000);
    cJSON_ArrayForEach(call, calls)
    {
        if (tree->count >= LSP_CALL_TREE_MAX)
            break;
        from = cJSON_GetObjectItem(call, "from");
        name = cJSON_GetObjectItem(from, "name");
        uri = cJSON_GetObjectItem(from, "uri");
        if (!cJSON_IsString(name) || !cJSON_IsString(uri) ||
            !lspUriToPath(uri->valuestring, path, sizeof(path)))
            continue;
        // Land on the call itself, not on the caller's name.
        if (!lsp_range_start(cJSON_GetArrayItem(cJSON_GetObjectItem(call, "fromRanges"), 0),
                             &line, &col) &&
            !lsp_range_start(cJSON_GetObjectItem(from, "selectionRange"), &line, &col))
            continue;
        recursive = 0;
        for (i = 0; i <= depth; i++)
            recursive |= strcmp(ancestors[i], name->valuestring) == 0;
        snprintf(label, sizeof(label), "%*s<- %s  %s:%d%s", depth * 3 + 1, "",
                 name->valuestring, lsp_basename(path), line + 1,
                 recursive ? "  (recursive)" : "");
        lsp_call_push(tree, label, path, line, lspFileColumn(lsp, path, line, col));
        if (!recursive && depth + 1 < max_depth)
        {
            ancestors[depth + 1] = name->valuestring;
            lsp_collect_callers(lsp, from, depth + 1, max_depth, ancestors, tree);
        }
    }
    cJSON_Delete(calls);
}

int lspIncomingCallTree(LspClient *lsp, struct buffer_t *buf, const int max_depth,
                        LspCallNode **out)
{
    char uri[PATH_MAX + 8];
    char path[PATH_MAX];
    char label[384];
    const char *ancestors[LSP_CALL_MAX_DEPTH + 1];
    cJSON *items;
    const cJSON *item;
    const cJSON *name;
    const cJSON *item_uri;
    CallTree tree = {NULL, 0, 0};
    int line;
    int col;
    *out = NULL;
    if (!lsp || lsp->state != LSP_READY || !buf || !lspBufferUri(buf, uri, sizeof(uri)))
        return -1;
    lsp_sync_if_dirty(lsp, buf);

    items = lsp_request_sync(lsp, "textDocument/prepareCallHierarchy",
                             lsp_position_params(lsp, buf, uri, buf->y, buf->x), 3000);
    item = cJSON_GetArrayItem(items, 0);
    name = cJSON_GetObjectItem(item, "name");
    item_uri = cJSON_GetObjectItem(item, "uri");
    if (!cJSON_IsString(name) || !cJSON_IsString(item_uri) ||
        !lspUriToPath(item_uri->valuestring, path, sizeof(path)) ||
        !lsp_range_start(cJSON_GetObjectItem(item, "selectionRange"), &line, &col))
    {
        cJSON_Delete(items);
        return -1;
    }

    // The function itself first, then who calls it.
    snprintf(label, sizeof(label), "%s  %s:%d", name->valuestring, lsp_basename(path), line + 1);
    lsp_call_push(&tree, label, path, line, lspFileColumn(lsp, path, line, col));
    ancestors[0] = name->valuestring;
    lsp_collect_callers(lsp, item, 0,
                        max_depth < 1 ? 1 : (max_depth > LSP_CALL_MAX_DEPTH ? LSP_CALL_MAX_DEPTH : max_depth),
                        ancestors, &tree);
    cJSON_Delete(items);
    *out = tree.nodes;
    return tree.count;
}

void lspFreeCallTree(LspCallNode *nodes, const int count)
{
    int i;
    for (i = 0; i < count; i++)
    {
        gfree(nodes[i].label);
        gfree(nodes[i].path);
    }
    gfree(nodes);
}
