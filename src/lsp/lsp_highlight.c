/**
 * @file lsp_highlight.c
 * @brief Document highlights and semantic tokens: what a server says about the names in a file
 * @details Two features, one idea: the server knows what a name is, the editor only draws it.
 *
 * Document highlight (textDocument/documentHighlight) paints the other uses of the word under the cursor,
 * with another background for the ones that assign it. It is asked once the cursor has rested on a word.
 *
 * Semantic tokens (textDocument/semanticTokens) colour names by what they are (function, parameter,
 * macro, ...), over what the syntax highlighter drew from the spelling alone. They are asked for each shown
 * buffer after every edit the server has caught up with; a server that only answers for a range (or a file
 * too big to take whole) is asked for the rows around the view.
 *
 * Nothing here waits for the server: answers land on the buffer (LspHighlightState) when they arrive, and
 * editorDrawPane() draws what is there. Between an edit and the next answer the tokens are stale: each is
 * drawn only where its text (kept as a hash) still is, so that typing in a line moves the colours with the
 * text instead of smearing them over the wrong words.
 */

#include "lsp/lsp_highlight.h"
#include "buffer/fold.h"
#include "lsp/completion.h"
#include "lsp/lsp_internal.h"
#include "base/append_buffer.h"
#include "base/define.h"
#include "base/galloc.h"
#include "base/utf8.h"
#include "buffer/buffer.h"
#include "buffer/syntax_highlighter.h"
#include "core/data.h"
#include "os/os.h"
#include "ui/split_screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern EditorConfig E;

// How long the cursor rests on a word before its uses are asked for.
#define HL_REST_MS 150
// Before asking again after the server cancelled a request (it was busy
// with a newer version of the text).
#define HL_RETRY_MS 300
// Past this many rows a server that can't answer for a range is asked for
// the whole file's tokens only once it is saved.
#define HL_BIG_FILE_ROWS 20000
// The JSON-RPC codes of a request the server gave up on because the
// document changed (ContentModified) or it was busy (ServerCancelled).
#define HL_CONTENT_MODIFIED (-32801)
#define HL_SERVER_CANCELLED (-32802)

// ─── Positions ───────────────────────────────────────────────────────────────

/**
 * @brief What one character counts for in the server's columns: its UTF-8
 * bytes, or UTF-16 code units (two for a character outside the BMP, which
 * is a 4-byte sequence).
 */
static int lsp_hl_units(const Utf8Char *c, const int utf8)
{
    if (utf8)
        return c->length;
    return c->length >= 4 ? 2 : 1;
}

int lspUnitsToIndex(const Row *row, const int units, const int utf8)
{
    int acc = 0;
    int i = 0;
    while (i < row->size && acc < units)
    {
        acc += lsp_hl_units(&row->characters[i], utf8);
        i++;
    }
    return i;
}

int lspIndexToUnits(const Row *row, const int index, const int utf8)
{
    int acc = 0;
    int i;
    for (i = 0; i < index && i < row->size; i++)
        acc += lsp_hl_units(&row->characters[i], utf8);
    return acc;
}

// A place in a row that only moves forward: tokens come in order, so each
// one is found from the one before instead of from the row's start (a
// minified line of a hundred thousand characters would take forever).
typedef struct
{
    const Row *row;
    int utf8;
    int index; // characters passed
    int units; // what they count for
} RowCursor;

static void row_cursor_start(RowCursor *rc, const Row *row, const int utf8)
{
    rc->row = row;
    rc->utf8 = utf8;
    rc->index = 0;
    rc->units = 0;
}

// The characters that end at or before `units`, like lspUnitsToIndex().
static int row_cursor_to(RowCursor *rc, const long long units)
{
    if (units < rc->units)
    {
        rc->index = 0;
        rc->units = 0;
    }
    while (rc->index < rc->row->size && rc->units < units)
    {
        rc->units += lsp_hl_units(&rc->row->characters[rc->index], rc->utf8);
        rc->index++;
    }
    return rc->index;
}

// ─── What a server can do ────────────────────────────────────────────────────

int lspTokenRoleForType(const char *name)
{
    static const struct
    {
        const char *name;
        int role;
    } table[] = {
        {"function", LSP_TOKEN_FUNCTION},   {"method", LSP_TOKEN_FUNCTION},
        {"decorator", LSP_TOKEN_FUNCTION},  {"parameter", LSP_TOKEN_PARAMETER},
        {"property", LSP_TOKEN_PROPERTY},   {"macro", LSP_TOKEN_CONSTANT},
        {"enumMember", LSP_TOKEN_CONSTANT}, {"type", LSP_TOKEN_TYPE},
        {"class", LSP_TOKEN_TYPE},          {"enum", LSP_TOKEN_TYPE},
        {"interface", LSP_TOKEN_TYPE},      {"struct", LSP_TOKEN_TYPE},
        {"typeParameter", LSP_TOKEN_TYPE},  {"concept", LSP_TOKEN_TYPE},
        {"namespace", LSP_TOKEN_TYPE},      {"variable", LSP_TOKEN_DEFAULT},
        {"keyword", LSP_TOKEN_KEYWORD},     {"modifier", LSP_TOKEN_KEYWORD},
        {"comment", LSP_TOKEN_COMMENT},
    };
    size_t i;
    if (!name)
        return LSP_TOKEN_NONE;
    // Strings, numbers, regexps and operators are the syntax highlighter's;
    // "unknown", "bracket" and "label" (clangd's) have no colour.
    for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
        if (strcmp(table[i].name, name) == 0)
            return table[i].role;
    return LSP_TOKEN_NONE;
}

cJSON *lspHighlightTokensCapabilities(void)
{
    static const char *const types[] = {
        "namespace", "type",     "class",     "enum",    "interface", "struct",
        "typeParameter", "parameter", "variable", "property", "enumMember", "event",
        "function",  "method",   "macro",     "keyword", "modifier",  "comment",
        "string",    "number",   "regexp",    "operator", "decorator"};
    cJSON *caps = cJSON_CreateObject();
    cJSON *requests = cJSON_CreateObject();
    cJSON *list = cJSON_CreateArray();
    size_t i;
    cJSON_AddBoolToObject(requests, "range", 1);
    cJSON_AddBoolToObject(requests, "full", 1);
    cJSON_AddItemToObject(caps, "requests", requests);
    for (i = 0; i < sizeof(types) / sizeof(types[0]); i++)
        cJSON_AddItemToArray(list, cJSON_CreateString(types[i]));
    cJSON_AddItemToObject(caps, "tokenTypes", list);
    list = cJSON_CreateArray();
    cJSON_AddItemToArray(list, cJSON_CreateString("deprecated"));
    cJSON_AddItemToObject(caps, "tokenModifiers", list);
    list = cJSON_CreateArray();
    cJSON_AddItemToArray(list, cJSON_CreateString("relative"));
    cJSON_AddItemToObject(caps, "formats", list);
    cJSON_AddBoolToObject(caps, "overlappingTokenSupport", 0);
    cJSON_AddBoolToObject(caps, "multilineTokenSupport", 0);
    // The syntax highlighter has coloured the text already: the server may
    // leave out what it would colour the same.
    cJSON_AddBoolToObject(caps, "augmentsSyntaxTokens", 1);
    return caps;
}

cJSON *lspHighlightWorkspaceCapabilities(void)
{
    cJSON *caps = cJSON_CreateObject();
    cJSON_AddBoolToObject(caps, "refreshSupport", 1);
    return caps;
}

// A provider that is there: true, or an options object (not false or null).
static int cap_enabled(const cJSON *item)
{
    return item && !cJSON_IsFalse(item) && !cJSON_IsNull(item);
}

// ─── Requests in flight ──────────────────────────────────────────────────────
// Each request made here is listed until its answer arrives. The list is
// checked against what the client itself still waits for (lsp->pending), so
// that a server that restarted, or one whose answer will never come, doesn't
// hold up the next request for its buffer.

typedef enum
{
    KIND_TOKENS,
    KIND_MARKS,
} RequestKind;

typedef struct
{
    LspClient *lsp; // NULL: the slot is free
    OsProc *proc;   // the server process it was sent to
    int id;
    int buffer_id;
    int kind;
    int seq;        // edit_seq + 1 it was asked at
    int ranged;
    int first, last;
    int stale;      // a refresh came meanwhile: the answer is not the latest
} Request;

#define HL_MAX_REQUESTS 32

static Request g_requests[HL_MAX_REQUESTS];

// Whether the server still owes this request an answer.
static int request_alive(const Request *r)
{
    int i;
    if (!r->lsp || r->lsp->proc != r->proc)
        return 0;
    for (i = 0; i < r->lsp->pending_count; i++)
        if (r->lsp->pending[i].id == r->id)
            return 1;
    return 0;
}

// Forgets the requests whose answer will never come.
static void requests_sweep(void)
{
    int i;
    for (i = 0; i < HL_MAX_REQUESTS; i++)
        if (g_requests[i].lsp && !request_alive(&g_requests[i]))
            g_requests[i].lsp = NULL;
}

static int request_in_flight(const int buffer_id, const int kind)
{
    int i;
    for (i = 0; i < HL_MAX_REQUESTS; i++)
        if (g_requests[i].lsp && g_requests[i].buffer_id == buffer_id &&
            g_requests[i].kind == kind && request_alive(&g_requests[i]))
            return 1;
    return 0;
}

static Request *request_slot(void)
{
    int i;
    for (i = 0; i < HL_MAX_REQUESTS; i++)
        if (!g_requests[i].lsp)
            return &g_requests[i];
    return NULL;
}

/**
 * @brief The request an answer is for, taken off the list. Copied into
 * `out`, since the slot is free from now on.
 * @return 0 when there is none (a restart, or the list was full).
 */
static int request_take(const LspClient *lsp, const char *message_json, Request *out)
{
    const int id = lsp_message_id(message_json);
    int i;
    for (i = 0; i < HL_MAX_REQUESTS; i++)
    {
        if (g_requests[i].lsp == lsp && g_requests[i].id == id && g_requests[i].proc == lsp->proc)
        {
            *out = g_requests[i];
            g_requests[i].lsp = NULL;
            return 1;
        }
    }
    return 0;
}

static void requests_forget(const LspClient *lsp)
{
    int i;
    for (i = 0; i < HL_MAX_REQUESTS; i++)
        if (g_requests[i].lsp == lsp)
            g_requests[i].lsp = NULL;
}

void lspHighlightReadCapabilities(LspClient *lsp, const cJSON *caps)
{
    const cJSON *provider;
    const cJSON *legend;
    const cJSON *list;
    const cJSON *item;
    int n;
    memset(&lsp->hl, 0, sizeof(lsp->hl));
    // lspStart() numbers its requests from 1 again: what was in flight to
    // the server that ran before could be mistaken for the new ones.
    requests_forget(lsp);
    if (!caps)
        return;
    lsp->hl.document_highlight = cap_enabled(cJSON_GetObjectItem(caps, "documentHighlightProvider"));

    provider = cJSON_GetObjectItem(caps, "semanticTokensProvider");
    if (!provider || !cJSON_IsObject(provider))
        return;
    legend = cJSON_GetObjectItem(provider, "legend");
    list = legend ? cJSON_GetObjectItem(legend, "tokenTypes") : NULL;
    if (!list || !cJSON_IsArray(list))
        return; // tokens that can't be told apart mean nothing
    n = 0;
    cJSON_ArrayForEach(item, list)
    {
        if (n >= LSP_TOKEN_TYPES_MAX)
            break;
        lsp->hl.token_roles[n++] = (unsigned char) lspTokenRoleForType(
            cJSON_IsString(item) ? item->valuestring : NULL);
    }
    lsp->hl.token_type_count = n;
    list = cJSON_GetObjectItem(legend, "tokenModifiers");
    n = 0;
    cJSON_ArrayForEach(item, list)
    {
        if (n < 32 && cJSON_IsString(item) && strcmp(item->valuestring, "deprecated") == 0)
            lsp->hl.deprecated_mask = 1u << n;
        n++;
    }
    lsp->hl.tokens_full = cap_enabled(cJSON_GetObjectItem(provider, "full"));
    lsp->hl.tokens_range = cap_enabled(cJSON_GetObjectItem(provider, "range"));
}

// ─── Answers ─────────────────────────────────────────────────────────────────

// FNV-1a over the bytes of characters [from, from + len) of a row.
static unsigned int row_hash(const Row *row, const int from, const int len)
{
    unsigned int h = 2166136261u;
    int i;
    int k;
    for (i = from; i < from + len && i < row->size; i++)
        for (k = 0; k < row->characters[i].length; k++)
            h = (h ^ row->characters[i].character[k]) * 16777619u;
    return h;
}

// A non-negative whole number that fits, from a JSON value: 0 on anything else.
static int json_count(const cJSON *item, const double max, double *out)
{
    if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > max)
        return 0;
    *out = item->valuedouble;
    return 1;
}

int lspDecodeSemanticTokens(const LspHighlightCaps *caps, const int utf8, const cJSON *data,
                            const Buffer *buf, LspToken **out)
{
    const cJSON *item;
    LspToken *tokens;
    LspToken *last;
    RowCursor rc;
    double v[5];
    double num;
    long long line = 0;
    long long col = 0;
    long long delta_line;
    long long delta_col;
    long long length;
    unsigned int mods;
    int type;
    int role;
    int strike;
    int start;
    int end;
    int filled = 0;
    int count = 0;
    int total;
    int cursor_line = -1;
    *out = NULL;
    if (!data || !cJSON_IsArray(data))
        return -1;
    total = cJSON_GetArraySize(data);
    if (total % 5 != 0)
        return -1;
    tokens = gcalloc((size_t) (total / 5) + 1, sizeof(LspToken));
    if (!tokens)
        return -1;
    memset(&rc, 0, sizeof(rc));

    // Not cJSON_GetArrayItem(): that walks from the start each time, and a
    // big file's answer is a hundred thousand numbers.
    cJSON_ArrayForEach(item, data)
    {
        if (!json_count(item, 4294967295.0, &num))
        {
            gfree(tokens);
            return -1;
        }
        v[filled++] = num;
        if (filled < 5)
            continue;
        filled = 0;

        delta_line = (long long) v[0];
        delta_col = (long long) v[1];
        length = (long long) v[2];
        type = v[3] < LSP_TOKEN_TYPES_MAX ? (int) v[3] : LSP_TOKEN_TYPES_MAX;
        mods = (unsigned int) v[4];
        if (delta_line > 0)
        {
            line += delta_line;
            col = delta_col;
        }
        else
        {
            col += delta_col;
        }

        role = type < caps->token_type_count ? caps->token_roles[type] : LSP_TOKEN_NONE;
        strike = caps->deprecated_mask && (mods & caps->deprecated_mask) ? 1 : 0;
        if ((role == LSP_TOKEN_NONE && !strike) || line >= buf->numrows || length <= 0)
            continue;

        if (line != cursor_line)
        {
            row_cursor_start(&rc, &buf->row[line], utf8);
            cursor_line = (int) line;
        }
        start = row_cursor_to(&rc, col);
        end = row_cursor_to(&rc, col + length);
        if (end <= start)
            continue;
        last = count ? &tokens[count - 1] : NULL;
        if (last && last->line == line && start < last->col + last->len)
            continue; // overlapping: the server wasn't allowed to
        tokens[count].line = (int) line;
        tokens[count].col = start;
        tokens[count].len = end - start;
        tokens[count].role = (unsigned char) role;
        tokens[count].strike = (unsigned char) strike;
        tokens[count].row_size = buf->row[line].size;
        tokens[count].hash = row_hash(&buf->row[line], start, end - start);
        count++;
    }
    *out = tokens;
    return count;
}

static int mark_cmp(const void *a, const void *b)
{
    const LspMark *x = a;
    const LspMark *y = b;
    if (x->line != y->line)
        return x->line < y->line ? -1 : 1;
    return x->col < y->col ? -1 : x->col > y->col;
}

int lspDecodeHighlights(const int utf8, const cJSON *result, const Buffer *buf, LspMark **out)
{
    const cJSON *item;
    const cJSON *range;
    const cJSON *kind;
    LspMark *marks;
    int sl, sc, el, ec;
    int start;
    int end;
    int count = 0;
    *out = NULL;
    if (!result || cJSON_IsNull(result))
        return 0;
    if (!cJSON_IsArray(result))
        return -1;
    marks = gcalloc((size_t) cJSON_GetArraySize(result) + 1, sizeof(LspMark));
    if (!marks)
        return -1;
    cJSON_ArrayForEach(item, result)
    {
        range = cJSON_GetObjectItem(item, "range");
        if (!range || !lspReadPosition(cJSON_GetObjectItem(range, "start"), &sl, &sc) ||
            !lspReadPosition(cJSON_GetObjectItem(range, "end"), &el, &ec))
            continue;
        if (sl != el || sl >= buf->numrows)
            continue; // a use that spans rows is not drawn
        start = lspUnitsToIndex(&buf->row[sl], sc, utf8);
        end = lspUnitsToIndex(&buf->row[sl], ec, utf8);
        if (end <= start)
            continue;
        kind = cJSON_GetObjectItem(item, "kind");
        marks[count].line = sl;
        marks[count].col = start;
        marks[count].len = end - start;
        marks[count].write = cJSON_IsNumber(kind) && kind->valueint == 3;
        count++;
    }
    qsort(marks, (size_t) count, sizeof(LspMark), mark_cmp);
    *out = marks;
    return count;
}

// ─── Drawing: what is over a row ─────────────────────────────────────────────

// The first of `n` items sorted by line whose line is not before `line`.
static int lower_bound_line(const void *items, const size_t size, const int n, const int line)
{
    int lo = 0;
    int hi = n;
    int mid;
    while (lo < hi)
    {
        mid = lo + (hi - lo) / 2;
        if (*(const int *) ((const char *) items + (size_t) mid * size) < line)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

// Adds a token to a row's overlay, keeping them sorted and apart.
static void overlay_add_token(LspRowOverlay *ov, const int start, const int end,
                              const LspToken *t)
{
    int at = ov->token_count;
    if (ov->token_count >= LSP_OVERLAY_MAX)
        return;
    while (at > 0 && ov->tokens[at - 1].start > start)
        at--;
    if (at > 0 && ov->tokens[at - 1].end > start)
        return;
    if (at < ov->token_count && ov->tokens[at].start < end)
        return;
    memmove(&ov->tokens[at + 1], &ov->tokens[at],
            (size_t) (ov->token_count - at) * sizeof(LspOverlayToken));
    ov->tokens[at].start = start;
    ov->tokens[at].end = end;
    ov->tokens[at].role = t->role;
    ov->tokens[at].strike = t->strike;
    ov->token_count++;
}

/**
 * @brief The tokens of row `file_row` that are still true of its text.
 * @details Tokens answered for the current text are all true. Otherwise a
 * token is looked for where it was, then shifted by what the edit did to
 * the row (its size changed: text was typed before it), and on the row the
 * rows above's change in number moved it to; it is kept only if the text
 * there is still the one it was asked for (the hash).
 */
static void overlay_tokens(const Buffer *buf, const int file_row, const int first, const int end,
                           LspRowOverlay *ov)
{
    const LspHighlightState *st = &buf->lsp_hl;
    const Row *row = &buf->row[file_row];
    const int fresh = st->tokens_seq == buf->edit_seq + 1;
    const int shift_rows = buf->numrows - st->tokens_numrows;
    int pass;
    int line;
    int i;
    int k;
    int col;
    int shifts[2];
    const LspToken *t;
    if (!st->tokens)
        return;
    for (pass = 0; pass < 2; pass++)
    {
        line = pass == 0 ? file_row : file_row - shift_rows;
        if (pass == 1 && (fresh || shift_rows == 0))
            break;
        if (line < 0 || line >= st->tokens_numrows)
            continue;
        for (i = lower_bound_line(st->tokens, sizeof(LspToken), st->tokens_count, line);
             i < st->tokens_count && st->tokens[i].line == line; i++)
        {
            t = &st->tokens[i];
            shifts[0] = 0;
            shifts[1] = row->size - t->row_size;
            for (k = 0; k < (fresh || shifts[1] == 0 ? 1 : 2); k++)
            {
                col = t->col + shifts[k];
                if (col < 0 || col + t->len > row->size)
                    continue;
                if (col + t->len <= first || col >= end)
                    break; // not in view: nothing to check
                if (!fresh && row_hash(row, col, t->len) != t->hash)
                    continue;
                overlay_add_token(ov, col, col + t->len, t);
                break;
            }
        }
    }
}

int lspHighlightMarksShown(const Buffer *buf)
{
    const ScreenLayout *layout = splitScreenGetLayout();
    if (!layout || layout->active_pane < 0 || layout->active_pane >= layout->num_panes)
        return 0;
    return layout->panes[layout->active_pane].buffer_id == buf->buffer_id;
}

int lspHighlightRowOverlay(const Buffer *buf, const int file_row, const int first, const int end,
                           const int marks, LspRowOverlay *ov)
{
    const LspHighlightState *st = &buf->lsp_hl;
    int i;
    ov->token_count = 0;
    ov->mark_count = 0;
    if (buf->type != FILE_BUFF || file_row < 0 || file_row >= buf->numrows)
        return 0;
    if (E.constantes.SEMANTIC_TOKENS && st->tokens_count > 0)
        overlay_tokens(buf, file_row, first, end, ov);
    if (marks && E.constantes.DOCUMENT_HIGHLIGHT && st->marks &&
        st->marks_seq == buf->edit_seq + 1)
    {
        for (i = lower_bound_line(st->marks, sizeof(LspMark), st->marks_count, file_row);
             i < st->marks_count && st->marks[i].line == file_row &&
             ov->mark_count < LSP_OVERLAY_MAX;
             i++)
        {
            if (st->marks[i].col + st->marks[i].len <= first || st->marks[i].col >= end)
                continue;
            ov->marks[ov->mark_count].start = st->marks[i].col;
            ov->marks[ov->mark_count].end = st->marks[i].col + st->marks[i].len;
            ov->marks[ov->mark_count].write = st->marks[i].write;
            ov->mark_count++;
        }
    }
    return ov->token_count > 0 || ov->mark_count > 0;
}

// ─── Drawing: applying it to a rendered row ──────────────────────────────────

static const char *role_color(const int role)
{
    switch (role)
    {
    case LSP_TOKEN_FUNCTION: return E.theme.COLOR_FUNCTION;
    case LSP_TOKEN_PARAMETER: return E.theme.COLOR_PARAMETER;
    case LSP_TOKEN_PROPERTY: return E.theme.COLOR_PROPERTY;
    case LSP_TOKEN_CONSTANT: return E.theme.COLOR_CONSTANT;
    case LSP_TOKEN_TYPE: return E.theme.COLOR_TYPE;
    case LSP_TOKEN_DEFAULT: return E.theme.COLOR_DEFAULT;
    case LSP_TOKEN_KEYWORD: return E.theme.COLOR_KEYWORD;
    case LSP_TOKEN_COMMENT: return E.theme.COLOR_COMMENT;
    default: return NULL;
    }
}

// The escape sequence at `s` (which starts with ESC): its length.
static int escape_length(const char *s, const int avail)
{
    int j = 1;
    if (j < avail && s[j] == '[')
    {
        j++;
        while (j < avail && !(s[j] >= '@' && s[j] <= '~'))
            j++;
        if (j < avail)
            j++;
        return j;
    }
    return avail > 1 ? 2 : 1;
}

/**
 * @brief What an SGR sequence does to the foreground: sets `restore` to the
 * sequence that sets the foreground the same way again, and *pure to
 * whether the sequence did nothing else.
 * @return 0 when it leaves the foreground alone (or isn't an SGR).
 */
static int sgr_foreground(const char *seq, const int len, char *restore, const size_t cap,
                          int *pure)
{
    int params[24];
    int n = 0;
    int cur = -1;
    int k;
    int changed = 0;
    int other = 0;
    const char *p;
    if (len < 3 || seq[1] != '[' || seq[len - 1] != 'm')
        return 0;
    for (p = seq + 2; p < seq + len - 1 && n < 24; p++)
    {
        if (*p >= '0' && *p <= '9')
            cur = (cur < 0 ? 0 : cur) * 10 + (*p - '0');
        else if (*p == ';')
        {
            params[n++] = cur < 0 ? 0 : cur;
            cur = -1;
        }
        else
            return 0; // a private or intermediate form this doesn't know
    }
    if (n < 24)
        params[n++] = cur < 0 ? 0 : cur;
    for (k = 0; k < n; k++)
    {
        if (params[k] == 0 || params[k] == 39)
        {
            snprintf(restore, cap, "\x1b[39m");
            changed = 1;
            other |= params[k] == 0;
        }
        else if ((params[k] >= 30 && params[k] <= 37) || (params[k] >= 90 && params[k] <= 97))
        {
            snprintf(restore, cap, "\x1b[%dm", params[k]);
            changed = 1;
        }
        else if (params[k] == 38 || params[k] == 48 || params[k] == 58)
        {
            if (k + 2 < n && params[k + 1] == 5)
            {
                if (params[k] == 38)
                {
                    snprintf(restore, cap, "\x1b[38;5;%dm", params[k + 2]);
                    changed = 1;
                }
                else
                    other = 1;
                k += 2;
            }
            else if (k + 4 < n && params[k + 1] == 2)
            {
                if (params[k] == 38)
                {
                    snprintf(restore, cap, "\x1b[38;2;%d;%d;%dm", params[k + 2], params[k + 3],
                             params[k + 4]);
                    changed = 1;
                }
                else
                    other = 1;
                k += 4;
            }
            else
                break; // malformed: the rest can't be read
        }
        else
            other = 1;
    }
    *pure = changed && !other;
    return changed;
}

// The label an inlay hint was drawn as starts like this (spliceInlayHints()
// in output.c) and ends with "\x1b[23m".
static int starts_hint(const char *s, const int avail)
{
    const char *comment = E.theme.COLOR_COMMENT;
    size_t cl;
    if (!comment)
        return 0;
    cl = strlen(comment);
    return avail >= (int) cl + 4 && memcmp(s, comment, cl) == 0 && memcmp(s + cl, "\x1b[3m", 4) == 0;
}

static int lsp_hl_is_blank(const char c)
{
    return c == ' ' || c == '\t';
}

char *lspHighlightApplyOverlay(const char *rendered, const int rendered_len, const int first,
                               const int lead_pad, const LspRowOverlay *ov, const int *hint_at,
                               const int hint_n, const char *row_bg, const int selected,
                               int *out_len)
{
    struct abuf ab = {NULL, 0, 0};
    // What the syntax highlighter last set the foreground to: what comes
    // back after a token, and what tells a comment it needn't be drawn again.
    char base[48];
    char restore[48];
    const char *bg_off = row_bg ? row_bg : "\x1b[49m";
    const char *fg_on = NULL;  // the token colour on screen, NULL: the row's own
    const char *bg_on = NULL;  // the mark colour on screen, NULL: the row's own
    int strike_on = 0;
    int fg_dirty = 0;
    int tok = 0;
    int mark = 0;
    int decided = -1;  // the token whose colour was decided
    int skip_token = 0;
    int hint = 0;
    int n = 0;
    int i = 0;
    int ri = 0;
    int idx;
    int j;
    int clen;
    int pure;
    int ends;
    const char *want_fg;
    const char *want_bg;
    int want_strike;
    const LspOverlayToken *t;
    char *out;
    unsigned char lead;

    // A NUL ends the row: highlight_line() counts its own in the length.
    while (n < rendered_len && rendered[n] != '\0')
        n++;
    snprintf(base, sizeof(base), "%s", E.theme.COLOR_DEFAULT ? E.theme.COLOR_DEFAULT : "\x1b[39m");

    while (i < n)
    {
        // An inlay hint's text: not the row's, so not counted, and drawn
        // as it is, off the marks' background.
        if (hint < hint_n && hint_at[hint] == ri && starts_hint(rendered + i, n - i))
        {
            if (bg_on)
                abAppend(&ab, bg_off, (int) strlen(bg_off));
            if (strike_on)
                abAppend(&ab, "\x1b[29m", 5);
            bg_on = NULL;
            strike_on = 0;
            fg_on = NULL; // what follows the hint puts the foreground back itself
            ends = n - i;
            for (j = i; j + 5 <= n; j++)
                if (memcmp(rendered + j, "\x1b[23m", 5) == 0)
                {
                    ends = j + 5 - i;
                    break;
                }
            abAppend(&ab, rendered + i, ends);
            i += ends;
            hint++;
            continue;
        }

        if (rendered[i] == '\x1b')
        {
            j = escape_length(rendered + i, n - i);
            if (sgr_foreground(rendered + i, j, restore, sizeof(restore), &pure))
            {
                if (pure && (size_t) j < sizeof(base))
                {
                    memcpy(base, rendered + i, (size_t) j);
                    base[j] = '\0';
                }
                else
                    memcpy(base, restore, sizeof(base));
                if (fg_on && pure)
                {
                    i += j; // the token's colour stays; the row's own comes back after it
                    continue;
                }
                abAppend(&ab, rendered + i, j);
                if (fg_on)
                    fg_dirty = 1;
            }
            else
                abAppend(&ab, rendered + i, j);
            i += j;
            continue;
        }

        lead = (unsigned char) rendered[i];
        clen = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : (lead >= 0xC0) ? 2 : 1;
        if (clen > n - i)
            clen = n - i;

        want_fg = fg_on;
        want_bg = NULL;
        want_strike = 0;
        if (ri >= lead_pad)
        {
            idx = first + ri - lead_pad;
            while (tok < ov->token_count && ov->tokens[tok].end <= idx)
                tok++;
            while (mark < ov->mark_count && ov->marks[mark].end <= idx)
                mark++;
            t = tok < ov->token_count && ov->tokens[tok].start <= idx ? &ov->tokens[tok] : NULL;
            if (t)
            {
                want_strike = t->strike;
                // Blanks inside a name keep what is on screen: they show no colour.
                if (!lsp_hl_is_blank(rendered[i]))
                {
                    if (decided != tok)
                    {
                        // A comment is drawn once, whole: text the highlighter
                        // already draws as one (its own words in it, like a
                        // doxygen tag, keep theirs).
                        skip_token = t->role == LSP_TOKEN_COMMENT && E.theme.COLOR_COMMENT &&
                                     strcmp(base, E.theme.COLOR_COMMENT) == 0;
                        decided = tok;
                    }
                    want_fg = skip_token ? NULL : role_color(t->role);
                }
            }
            else
                want_fg = NULL;
            if (!selected && mark < ov->mark_count && ov->marks[mark].start <= idx)
                want_bg = ov->marks[mark].write ? E.theme.HIGHLIGHT_WRITE_BACKGROUND
                                                : E.theme.HIGHLIGHT_BACKGROUND;
        }
        else
            want_fg = NULL;

        if (want_bg != bg_on)
        {
            abAppend(&ab, want_bg ? want_bg : bg_off, (int) strlen(want_bg ? want_bg : bg_off));
            bg_on = want_bg;
        }
        if (want_strike != strike_on)
        {
            abAppend(&ab, want_strike ? "\x1b[9m" : "\x1b[29m", want_strike ? 4 : 5);
            strike_on = want_strike;
        }
        if (want_fg != fg_on || (fg_dirty && want_fg))
        {
            if (want_fg)
                abAppend(&ab, want_fg, (int) strlen(want_fg));
            else
                abAppend(&ab, base, (int) strlen(base));
            fg_on = want_fg;
        }
        fg_dirty = 0;
        abAppend(&ab, rendered + i, clen);
        i += clen;
        ri++;
    }
    // Nothing of it may reach what is printed next (the padding, the
    // diagnostic after the line).
    if (bg_on)
        abAppend(&ab, bg_off, (int) strlen(bg_off));
    if (strike_on)
        abAppend(&ab, "\x1b[29m", 5);
    if (fg_on)
        abAppend(&ab, base, (int) strlen(base));

    out = galloc((size_t) ab.len + 1);
    if (ab.len)
        memcpy(out, ab.b, (size_t) ab.len);
    out[ab.len] = '\0';
    *out_len = ab.len;
    abFree(&ab);
    return out;
}

// ─── Asking ──────────────────────────────────────────────────────────────────

/**
 * @brief Sends `method` with `params` (taken over) and lists the request.
 * @return 0 when it couldn't be (the list is full).
 */
static int send_request(LspClient *lsp, const Buffer *buf, const char *method, cJSON *params,
                        const int kind, const int ranged, const int first, const int last,
                        void (*callback)(LspClient *, const char *))
{
    Request *slot = request_slot();
    cJSON *req;
    char *msg;
    int id;
    // A request the client can't keep track of would be sent again at
    // every tick, to a server that is already behind.
    if (!slot || lsp->pending_count >= LSP_MAX_PENDING)
    {
        cJSON_Delete(params);
        return 0;
    }
    id = lsp->next_id++;
    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", id);
    cJSON_AddStringToObject(req, "method", method);
    cJSON_AddItemToObject(req, "params", params);
    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_track_pending(lsp, id, callback);
    gfree(msg);
    cJSON_Delete(req);

    slot->lsp = lsp;
    slot->proc = lsp->proc;
    slot->id = id;
    slot->buffer_id = buf->buffer_id;
    slot->kind = kind;
    slot->seq = buf->edit_seq + 1;
    slot->ranged = ranged;
    slot->first = first;
    slot->last = last;
    slot->stale = 0;
    return 1;
}

static cJSON *position_json(const int line, const int character)
{
    cJSON *pos = cJSON_CreateObject();
    cJSON_AddNumberToObject(pos, "line", line);
    cJSON_AddNumberToObject(pos, "character", character);
    return pos;
}

static cJSON *text_document_json(const char *uri)
{
    cJSON *td = cJSON_CreateObject();
    cJSON_AddStringToObject(td, "uri", uri);
    return td;
}

// The error code of an answer, or 0 when it isn't an error.
static int answer_error(const cJSON *root)
{
    const cJSON *error = cJSON_GetObjectItem(root, "error");
    const cJSON *code;
    if (!error)
        return 0;
    code = cJSON_GetObjectItem(error, "code");
    return cJSON_IsNumber(code) && code->valueint ? code->valueint : -1;
}

static void on_tokens_answer(LspClient *lsp, const char *json)
{
    Request req;
    Buffer *buf;
    cJSON *root;
    const cJSON *result;
    LspHighlightState *st;
    LspToken *tokens = NULL;
    int n;
    int code;
    if (!request_take(lsp, json, &req))
        return;
    buf = bufferFindById(req.buffer_id);
    root = buf ? lspMessageParse(json) : NULL;
    if (!root)
        return;
    st = &buf->lsp_hl;
    code = answer_error(root);
    if (code)
    {
        // The server dropped it for a newer text or a busy moment: again, in
        // a little while. Any other error: not before the text changes.
        if (code == HL_CONTENT_MODIFIED || code == HL_SERVER_CANCELLED)
            st->tokens_retry_at = os_monotonic_ms() + HL_RETRY_MS;
        else
            st->tokens_error_seq = req.seq;
        lspMessageFree(root);
        return;
    }
    // Edited meanwhile: its rows and columns are for text that is gone, and
    // checking them against the new text would give wrong tokens that look
    // right. Keep what is drawn; the next tick asks again.
    if (req.seq != buf->edit_seq + 1)
    {
        lspMessageFree(root);
        return;
    }
    result = cJSON_GetObjectItem(root, "result");
    if (!result || cJSON_IsNull(result))
        n = 0;
    else
        n = lspDecodeSemanticTokens(&lsp->hl, lsp->utf8_positions, cJSON_GetObjectItem(result, "data"),
                                    buf, &tokens);
    lspMessageFree(root);
    if (n < 0)
    {
        st->tokens_error_seq = req.seq;
        return;
    }
    gfree(st->tokens);
    st->tokens = tokens;
    st->tokens_count = n;
    st->tokens_numrows = buf->numrows;
    st->tokens_ranged = req.ranged;
    st->tokens_first = req.first;
    st->tokens_last = req.last;
    // A refresh that came while this was on its way wants newer ones than
    // it can have: not current, so the next tick asks again.
    st->tokens_seq = req.stale ? 0 : req.seq;
}

/**
 * @brief The rows [first, last) of `buf` the panes showing it cover, with a
 * margin of `margin` screens each way (so that scrolling a page doesn't wait
 * for the server). 0 when no pane shows it.
 */
static int view_rows(const Buffer *buf, const int margin, int *first, int *last)
{
    const ScreenLayout *layout = splitScreenGetLayout();
    const EditorPane *pane;
    int extra;
    int found = 0;
    int i;
    if (!layout)
        return 0;
    for (i = 0; i < layout->num_panes; i++)
    {
        pane = &layout->panes[i];
        if (pane->buffer_id != buf->buffer_id)
            continue;
        extra = margin ? (pane->height * 2 > 50 ? pane->height * 2 : 50) : 0;
        if (!found || pane->y_offset - extra < *first)
            *first = pane->y_offset - extra;
        if (!found || foldViewBottom(buf, pane->y_offset, pane->height) + extra > *last)
            *last = foldViewBottom(buf, pane->y_offset, pane->height) + extra;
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

static void tokens_refresh(Buffer *buf)
{
    LspHighlightState *st = &buf->lsp_hl;
    const LspHighlightCaps *caps;
    LspClient *lsp;
    cJSON *params;
    cJSON *range;
    char uri[PATH_MAX + 8];
    int first = 0;
    int last = 0;
    int vfirst = 0;
    int vlast = 0;
    int ranged;
    int big;
    if (!E.constantes.SEMANTIC_TOKENS || !buf || buf->type != FILE_BUFF || !buf->b_lsp_open)
        return;
    // Only once the server has the latest text: asking earlier would get
    // positions for an older version of the rows.
    if (buf->edit_seq != buf->lsp_synced_seq)
        return;
    lsp = lspClientForBuffer(buf);
    if (!lsp || lsp->state != LSP_READY)
        return;
    caps = &lsp->hl;
    if (!caps->tokens_full && !caps->tokens_range)
        return;
    if (os_monotonic_ms() < st->tokens_retry_at || st->tokens_error_seq == buf->edit_seq + 1 ||
        request_in_flight(buf->buffer_id, KIND_TOKENS))
        return;

    big = buf->numrows > HL_BIG_FILE_ROWS;
    ranged = caps->tokens_range && (!caps->tokens_full || big);
    if (ranged)
    {
        if (!view_rows(buf, 1, &first, &last))
            return;
        view_rows(buf, 0, &vfirst, &vlast);
        if (st->tokens_seq == buf->edit_seq + 1 && st->tokens_ranged &&
            vfirst >= st->tokens_first && vlast <= st->tokens_last)
            return;
    }
    else
    {
        if (st->tokens_seq == buf->edit_seq + 1)
            return;
        // A whole big file's tokens are megabytes: a pause in typing is not
        // the time, saving is.
        if (big && buf->dirty && st->tokens)
            return;
        last = buf->numrows;
    }
    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    params = cJSON_CreateObject();
    cJSON_AddItemToObject(params, "textDocument", text_document_json(uri));
    if (ranged)
    {
        range = cJSON_CreateObject();
        cJSON_AddItemToObject(range, "start", position_json(first, 0));
        cJSON_AddItemToObject(range, "end", position_json(last, 0));
        cJSON_AddItemToObject(params, "range", range);
    }
    send_request(lsp, buf, ranged ? "textDocument/semanticTokens/range" : "textDocument/semanticTokens/full",
                 params, KIND_TOKENS, ranged, first, last, on_tokens_answer);
}

// ─── The word under the cursor ───────────────────────────────────────────────

static void marks_clear(LspHighlightState *st)
{
    gfree(st->marks);
    st->marks = NULL;
    st->marks_count = 0;
    st->marks_seq = 0;
}

static int cursor_in_marks(const Buffer *buf)
{
    const LspHighlightState *st = &buf->lsp_hl;
    int i;
    for (i = lower_bound_line(st->marks, sizeof(LspMark), st->marks_count, buf->y);
         i < st->marks_count && st->marks[i].line == buf->y; i++)
        if (st->marks[i].col <= buf->x && buf->x <= st->marks[i].col + st->marks[i].len)
            return 1;
    return 0;
}

static void on_marks_answer(LspClient *lsp, const char *json)
{
    Request req;
    Buffer *buf;
    cJSON *root;
    LspHighlightState *st;
    LspMark *marks = NULL;
    int n;
    int code;
    if (!request_take(lsp, json, &req))
        return;
    buf = bufferFindById(req.buffer_id);
    root = buf ? lspMessageParse(json) : NULL;
    if (!root)
        return;
    st = &buf->lsp_hl;
    code = answer_error(root);
    if (code)
    {
        // Retried at the same place a little later; other errors are not
        // asked again there (asked_* says it was).
        if (code == HL_CONTENT_MODIFIED || code == HL_SERVER_CANCELLED)
        {
            st->asked_seq = 0;
            st->marks_retry_at = os_monotonic_ms() + HL_RETRY_MS;
        }
        lspMessageFree(root);
        return;
    }
    if (req.seq != buf->edit_seq + 1)
    {
        lspMessageFree(root);
        return; // edited meanwhile
    }
    n = lspDecodeHighlights(lsp->utf8_positions, cJSON_GetObjectItem(root, "result"), buf, &marks);
    lspMessageFree(root);
    if (n < 0)
        return;
    marks_clear(st);
    st->marks = marks;
    st->marks_count = n;
    st->marks_seq = req.seq;
    // The cursor moved off the word while the server thought: what is
    // under it now is for another answer.
    if (!cursor_in_marks(buf))
    {
        marks_clear(st);
        // Back on the word later, it is asked again; where it was asked
        // for and nothing came back, it is not.
        if (buf->x != st->asked_x || buf->y != st->asked_y)
            st->asked_seq = 0;
    }
}

// Whether the cursor is on, or just after, a word.
static int cursor_on_word(const Buffer *buf)
{
    const Row *row;
    if (buf->y < 0 || buf->y >= buf->numrows)
        return 0;
    row = &buf->row[buf->y];
    return (buf->x < row->size && is_word_char(&row->characters[buf->x])) ||
           (buf->x > 0 && buf->x <= row->size && is_word_char(&row->characters[buf->x - 1]));
}

static void marks_refresh(Buffer *buf)
{
    LspHighlightState *st = &buf->lsp_hl;
    LspClient *lsp;
    cJSON *params;
    char uri[PATH_MAX + 8];
    long long now;
    if (!E.constantes.DOCUMENT_HIGHLIGHT || !buf || buf->type != FILE_BUFF || !buf->b_lsp_open)
        return;
    now = os_monotonic_ms();

    // How long the cursor has been where it is.
    if (st->rest_buffer != buf->buffer_id || st->rest_x != buf->x || st->rest_y != buf->y)
    {
        st->rest_buffer = buf->buffer_id;
        st->rest_x = buf->x;
        st->rest_y = buf->y;
        st->rest_since = now;
    }
    // The uses stay while the cursor is in one of them (moving along the
    // word, or to another use of it), and only for the text they were
    // asked for.
    if (st->marks_count > 0 && (st->marks_seq != buf->edit_seq + 1 || !cursor_in_marks(buf)))
    {
        marks_clear(st);
        st->asked_seq = 0; // coming back to the word asks again
    }
    if (st->marks_count > 0 || !cursor_on_word(buf))
        return;
    if (now - st->rest_since < HL_REST_MS || now < st->marks_retry_at)
        return;
    if (buf->edit_seq != buf->lsp_synced_seq)
        return;
    if (st->asked_seq == buf->edit_seq + 1 && st->asked_x == buf->x && st->asked_y == buf->y)
        return; // asked here already, and it had nothing (or is on its way)
    lsp = lspClientForBuffer(buf);
    if (!lsp || lsp->state != LSP_READY || !lsp->hl.document_highlight ||
        request_in_flight(buf->buffer_id, KIND_MARKS) || !lspBufferUri(buf, uri, sizeof(uri)))
        return;

    params = cJSON_CreateObject();
    cJSON_AddItemToObject(params, "textDocument", text_document_json(uri));
    cJSON_AddItemToObject(params, "position",
                          position_json(buf->y, lspIndexToUnits(&buf->row[buf->y], buf->x,
                                                                lsp->utf8_positions)));
    if (send_request(lsp, buf, "textDocument/documentHighlight", params, KIND_MARKS, 0, 0, 0,
                     on_marks_answer))
    {
        st->asked_x = buf->x;
        st->asked_y = buf->y;
        st->asked_seq = buf->edit_seq + 1;
    }
}

void lspHighlightTick(void)
{
    const ScreenLayout *layout;
    Buffer *buf;
    int i;
    if (!E.constantes.LSP)
        return;
    requests_sweep();
    layout = splitScreenGetLayout();
    if (!layout)
        return;
    for (i = 0; i < layout->num_panes; i++)
    {
        buf = bufferFindById(layout->panes[i].buffer_id);
        if (buf)
            tokens_refresh(buf);
    }
    if (layout->active_pane >= 0 && layout->active_pane < layout->num_panes)
    {
        buf = bufferFindById(layout->panes[layout->active_pane].buffer_id);
        if (buf)
            marks_refresh(buf);
    }
}

void lspHighlightRefresh(LspClient *lsp)
{
    Buffer *b;
    int first_id;
    int i;
    for (i = 0; i < HL_MAX_REQUESTS; i++)
        if (g_requests[i].lsp == lsp && g_requests[i].kind == KIND_TOKENS)
            g_requests[i].stale = 1;
    if (!E.buffers)
        return;
    first_id = E.buffers->buffer_id;
    b = E.buffers;
    do
    {
        if (b->type == FILE_BUFF && b->b_lsp_open && lspClientForBuffer(b) == lsp)
        {
            // Not current any more, though still drawn (where it still
            // matches) until the new ones come.
            b->lsp_hl.tokens_seq = 0;
            b->lsp_hl.tokens_error_seq = 0;
            b->lsp_hl.tokens_retry_at = 0;
        }
        b = b->next;
    } while (b->buffer_id != first_id);
}

void lspHighlightFree(LspHighlightState *state)
{
    gfree(state->tokens);
    gfree(state->marks);
    memset(state, 0, sizeof(*state));
}
