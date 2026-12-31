/**
 * @file lsp_sync.c
 * @brief Keeping the server's copy of a document in step with the buffer
 * @details didOpen, didChange (whole text or only the range that changed) and didClose, and the document
 * versions, URIs and positions they need: UTF-8 against UTF-16 columns, file:// URIs, finding the
 * buffer a URI names.
 */

#include "lsp/completion.h"
#include "lsp/lsp_compile.h"
#include "lsp/lsp_highlight.h"
#include "lsp/lsp_internal.h"
#include "buffer/buffer.h"
#include "base/define.h"
#include "base/galloc.h"
#include "os/os.h"
#include "core/output.h"
#include "base/project_files.h"
#include "ui/split_screen.h"
#include "base/utf8.h"
#include "base/cJSON.h"
#include "core/data.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

extern EditorConfig E;

/**
 * @brief Pushes `buf` to the server if it changed since the last sync.
 * Position-based requests (hover, signature help, code actions) are
 * answered against the server's copy of the document, which otherwise only
 * catches up on the sync/completion debounce.
 */
void lsp_sync_if_dirty(LspClient *lsp, struct buffer_t *buf)
{
    if (!buf->b_lsp_open || buf->edit_seq == buf->lsp_synced_seq)
        return;
    lspDidChange(lsp, buf);
    buf->lsp_synced_seq = buf->edit_seq;
}

/**
 * @brief The active pane's cursor, in 0-based screen coordinates — where
 * the hover/signature popup anchors. Read when the response arrives, not
 * when the request goes out: by then the pane has been redrawn, so its
 * cursor matches the buffer's.
 */
void lsp_cursor_screen_pos(int *x, int *y)
{
    EditorPane *active = splitScreenGetActivePane();
    struct buffer_t *buf = bufferFindById(active->buffer_id);
    *x = active->cursor_x + active->origin_x + (buf ? editorGutterWidth(buf) : 0);
    *y = active->cursor_y + active->origin_y;
}

/**
 * @brief A file's URI, as sent to the server: file:// + the path — with a
 * third slash before a drive letter ("C:/dir/f.c" -> file:///C:/dir/f.c).
 */
void lspPathToUri(const char *path, char *uri, const size_t uri_size)
{
    snprintf(uri, uri_size, "file://%s%s", path[0] == '/' ? "" : "/", path);
}

static int hexDigitValue(const char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/**
 * @brief The local path a `file://` URI from the server names.
 * @details Percent-escapes are decoded — servers escape spaces as %20, and
 * on Windows many send the drive as "c%3A" — and on Windows the leading
 * slash before the drive is dropped and the drive letter upper-cased, to
 * match the paths realpath() gives the editor's own buffers.
 * @return 1 on success, 0 if `uri` isn't a file:// URI.
 */
int lspUriToPath(const char *uri, char *out, const size_t out_size)
{
    const char *p;
    size_t n = 0;
    int hi;
    int lo;

    if (!uri || strncmp(uri, "file://", 7) != 0 || out_size == 0)
        return 0;
    p = uri + 7;
    while (*p && n + 1 < out_size)
    {
        hi = p[0] == '%' ? hexDigitValue(p[1]) : -1;
        lo = hi >= 0 ? hexDigitValue(p[2]) : -1;
        if (hi >= 0 && lo >= 0)
        {
            out[n++] = (char) (hi * 16 + lo);
            p += 3;
        }
        else
            out[n++] = *p++;
    }
    out[n] = '\0';
    // "/C:/dir" -> "C:/dir", with the drive letter upper-cased as the
    // editor's own paths have it (only where drive letters exist).
    if (out[0] == '/' && os_path_drive_length(out + 1) > 0)
        memmove(out, out + 1, strlen(out));
    if (os_path_drive_length(out) > 0)
        out[0] = (char) toupper((unsigned char) out[0]);
    return 1;
}

/**
 * @brief Do two paths name the same file? (Case-insensitively on Windows,
 * where file names are.)
 */
static int lspSamePath(const char *a, const char *b)
{
    return os_path_equal(a, b);
}

/**
 * @brief Maps a `file://...` URI (as sent back by the server in
 * publishDiagnostics) to the buffer_id of the matching open buffer, or -1.
 */
int lsp_find_buffer_id_by_uri(const char *uri)
{
    int first_buffer_id;
    struct buffer_t *b;
    char path[PATH_MAX];
    char *fullname_str;
    int same;
    if (E.buffers == NULL || !lspUriToPath(uri, path, sizeof(path))) return -1;
    first_buffer_id = E.buffers->buffer_id;
    b = E.buffers;
    do
    {
        if (b->type == FILE_BUFF && b->fullname)
        {
            fullname_str = (char*) utf8ToString(b->fullname);
            same = fullname_str && lspSamePath(fullname_str, path);
            gfree(fullname_str);

            if (same)
                return b->buffer_id;
        }
        b = b->next;
    } while (b->buffer_id != first_buffer_id);
    return -1;
}

/**
 * @brief Reads an LSP Position ({"line": n, "character": n}).
 * @return 0 if either field is missing, not a number, or negative — a
 * malformed edit from a server is skipped rather than applied somewhere.
 */
int lspReadPosition(const cJSON *pos, int *line, int *col)
{
    const cJSON *l = cJSON_GetObjectItem(pos, "line");
    const cJSON *c = cJSON_GetObjectItem(pos, "character");
    if (!cJSON_IsNumber(l) || !cJSON_IsNumber(c) || l->valueint < 0 || c->valueint < 0)
        return 0;
    *line = l->valueint;
    *col = c->valueint;
    return 1;
}

int lspServerColumn(const LspClient *lsp, const struct buffer_t *buf, const int line, const int col)
{
    if (!buf || line < 0 || line >= buf->numrows)
        return col;
    return lspIndexToUnits(&buf->row[line], col, lsp->utf8_positions);
}

int lspBufferColumn(const LspClient *lsp, const struct buffer_t *buf, const int line, const int units)
{
    if (!buf || line < 0 || line >= buf->numrows)
        return units;
    return lspUnitsToIndex(&buf->row[line], units, lsp->utf8_positions);
}

int lspTextColumn(const LspClient *lsp, const char *text, const int units)
{
    const size_t len = strlen(text);
    size_t i = 0;
    int counted = 0;
    int index = 0;
    Utf8Char c;
    while (i < len && counted < units)
    {
        utf8CreateChar((const unsigned char *) text + i, &c);
        counted += lsp->utf8_positions ? c.length : (c.length >= 4 ? 2 : 1);
        i += (size_t) c.length;
        index++;
    }
    return index;
}

/**
 * @brief Text of 0-based line `line` of `path`, galloc'd, or NULL. Taken
 * from an open buffer of that file when there is one (it may hold unsaved
 * changes the positions refer to), else read from disk.
 */
char *lspLineText(const char *uri, const char *path, const int line)
{
    const int buffer_id = lsp_find_buffer_id_by_uri(uri);
    struct buffer_t *buf = buffer_id >= 0 ? bufferFindById(buffer_id) : NULL;
    FILE *f;
    char chunk[512];
    char *out = NULL;
    size_t len = 0;
    size_t n;
    char *grown;
    int current = 0;

    if (buf)
        return (line >= 0 && line < buf->numrows)
                   ? (char *) utf8ToString(buf->row[line].characters)
                   : NULL;

    f = fopen(path, "rb");
    if (!f)
        return NULL;
    while (current <= line && fgets(chunk, sizeof(chunk), f))
    {
        if (current == line)
        {
            n = strcspn(chunk, "\r\n");
            grown = grealloc(out, len + n + 1);
            if (!grown)
                break;
            out = grown;
            memcpy(out + len, chunk, n);
            len += n;
            out[len] = '\0';
        }
        if (strchr(chunk, '\n'))
            current++;
    }
    fclose(f);
    return out;
}

int lspFileColumn(const LspClient *lsp, const char *path, const int line, const int units)
{
    char uri[PATH_MAX + 8];
    char *text;
    int col;
    lspPathToUri(path, uri, sizeof(uri));
    text = lspLineText(uri, path, line);
    if (!text)
        return units;
    col = lspTextColumn(lsp, text, units);
    gfree(text);
    return col;
}

/**
 * @brief Builds the "file://<path>" URI for `buf` into `uri`.
 * @details Every LSP request needs this, and each site used to inline
 * `snprintf(uri, ..., "file://%s", (char*) utf8ToString(buf->fullname))`,
 * which had two problems repeated seven times over: it leaked the string
 * utf8ToString() mallocs (only lspDidClose() freed it), and it walked
 * straight into utf8ToString()'s unguarded `while (*string->character)`
 * when fullname was NULL. That isn't hypothetical — a scratch
 * EXPLORER_BUFF (the explorer sidebar, "*search*", "*tree*") has fullname
 * NULL by design, so pressing CTRL-x h with the search results focused
 * was a null dereference.
 * @return 1 on success, 0 if this buffer has no backing file — callers
 * bail on 0 rather than send the server a request for a document that
 * doesn't exist.
 */
int lspBufferUri(const struct buffer_t *buf, char *uri, size_t uri_size)
{
    char *full;
    if (!buf || !buf->fullname)
        return 0;

    full = (char *) utf8ToString(buf->fullname);
    if (!full)
        return 0;

    lspPathToUri(full, uri, uri_size);
    gfree(full);
    return 1;
}

/**
 * @brief The version number sent with a buffer's didOpen/didChange.
 * @details The spec requires it to increase with every change. edit_seq
 * never goes down (unlike `dirty`, which saving resets), and every
 * didChange follows at least one edit, so each one is above the last.
 */
static int lspDocumentVersion(const struct buffer_t* buf)
{
    return buf->edit_seq + 1;
}

/**
 * @brief Keeps `text` (which bufferToText() allocated) as what the server
 * now has for `buf`, or frees it when the server syncs full text anyway.
 */
static void lspRememberSentText(LspClient* lsp, struct buffer_t* buf, char* text)
{
    gfree(buf->lsp_sent_text);
    buf->lsp_sent_text = NULL;
    buf->lsp_sent_len = 0;
    if (!lsp->sync_incremental)
    {
        gfree(text);
        return;
    }
    buf->lsp_sent_text = text;
    buf->lsp_sent_len = strlen(text);
}

/**
 * @brief The LSP position of byte `offset` in `text`.
 * @details "character" counts UTF-8 bytes when the server agreed to
 * utf-8 positions, UTF-16 code units otherwise (the LSP default): one per
 * code point, two for a code point outside the BMP (4-byte sequences).
 */
static cJSON* lspPositionAt(const LspClient* lsp, const char* text, size_t offset)
{
    cJSON* pos;
    size_t i;
    size_t line_start;
    int line;
    int character;
    unsigned char c;
    line = 0;
    line_start = 0;
    for (i = 0; i < offset; i++)
    {
        if (text[i] == '\n')
        {
            line++;
            line_start = i + 1;
        }
    }
    character = 0;
    for (i = line_start; i < offset; i++)
    {
        c = (unsigned char)text[i];
        if (lsp->utf8_positions)
            character++;
        else if ((c & 0xC0) != 0x80)
            character += (c >= 0xF0) ? 2 : 1;
    }
    pos = cJSON_CreateObject();
    cJSON_AddNumberToObject(pos, "line", line);
    cJSON_AddNumberToObject(pos, "character", character);
    return pos;
}

/**
 * @brief One incremental contentChanges entry turning `old_text` into
 * `new_text`, or NULL when they are the same.
 * @details Rather than logging every edit, this compares the text the
 * server has with the buffer's: everything between the common prefix and
 * the common suffix is the changed range. A burst of edits in different
 * places becomes one larger range, which is still correct. Both ends are
 * moved off the middle of a UTF-8 sequence so the positions are valid.
 */
static cJSON* lspIncrementalChange(const LspClient* lsp,
                                   const char* old_text, size_t old_len,
                                   const char* new_text, size_t new_len)
{
    size_t prefix;
    size_t suffix;
    size_t max_suffix;
    cJSON* change;
    cJSON* range;
    char* inserted;
    prefix = 0;
    while (prefix < old_len && prefix < new_len && old_text[prefix] == new_text[prefix])
        prefix++;
    if (prefix == old_len && prefix == new_len)
        return NULL;
    while (prefix > 0 && ((unsigned char)old_text[prefix] & 0xC0) == 0x80)
        prefix--;

    max_suffix = (old_len < new_len ? old_len : new_len) - prefix;
    suffix = 0;
    while (suffix < max_suffix &&
           old_text[old_len - 1 - suffix] == new_text[new_len - 1 - suffix])
        suffix++;
    while (suffix > 0 && ((unsigned char)old_text[old_len - suffix] & 0xC0) == 0x80)
        suffix--;

    inserted = galloc(new_len - suffix - prefix + 1);
    if (!inserted)
        return NULL;
    memcpy(inserted, new_text + prefix, new_len - suffix - prefix);
    inserted[new_len - suffix - prefix] = '\0';

    range = cJSON_CreateObject();
    cJSON_AddItemToObject(range, "start", lspPositionAt(lsp, old_text, prefix));
    cJSON_AddItemToObject(range, "end", lspPositionAt(lsp, old_text, old_len - suffix));
    change = cJSON_CreateObject();
    cJSON_AddItemToObject(change, "range", range);
    cJSON_AddStringToObject(change, "text", inserted);
    gfree(inserted);
    return change;
}

void lspDidOpen(LspClient* lsp, struct buffer_t* buf)
{
    char uri[PATH_MAX + 8];
    char* text;
    struct lspServerConfig_t* file_cfg;
    const char* language_id;
    cJSON* root;
    cJSON* params;
    cJSON* textDoc;
    char* msg;
    if (!lsp || !buf)
        return;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    text = bufferToText(buf);
    if (!text) return;
    lspCompileBeforeOpen(lsp, buf);

    // The buffer's OWN registered server config, not lsp->language_id (the
    // whole client's session-wide value, set once from whichever file
    // started the server). Several extensions can share one real server
    // with a different language id each — that's the entire point of the
    // nodejs package registering typescript-language-server under
    // "javascript"/"typescript"/"javascriptreact"/"typescriptreact" — and
    // this used to send every file after the first under the *first*
    // file's language id regardless. For a server that dispatches parsing
    // on languageId (typescript-language-server does — it's exactly how
    // it tells .ts's type annotations from .js), that turned into TS
    // syntax reported as JS syntax errors the moment a JS file happened
    // to be opened first in the session.
    file_cfg = lspServerConfigFor(buf->fullname);
    language_id = (file_cfg && file_cfg->language_id[0])
                                   ? file_cfg->language_id
                                   : (lsp->language_id[0] ? lsp->language_id : "c");

    root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", "textDocument/didOpen");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddStringToObject(textDoc, "languageId", language_id);
    cJSON_AddNumberToObject(textDoc, "version", lspDocumentVersion(buf));
    cJSON_AddStringToObject(textDoc, "text", text);
    cJSON_AddItemToObject(params, "textDocument", textDoc);
    cJSON_AddItemToObject(root, "params", params);

    msg = cJSON_PrintUnformatted(root);
    lsp_send(lsp, msg);

    lspRememberSentText(lsp, buf, text);
    gfree(msg);
    cJSON_Delete(root);
}

void lspDidChange(LspClient* lsp, struct buffer_t* buf)
{
    char uri[PATH_MAX + 8];
    char* text;
    size_t len;
    cJSON* root;
    cJSON* params;
    cJSON* textDoc;
    cJSON* changes;
    cJSON* change;
    char* msg;
    if (!lsp || !buf || lsp->state != LSP_READY)
        return;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    text = bufferToText(buf);
    if (!text) return;
    len = strlen(text);

    if (lsp->sync_incremental && buf->lsp_sent_text)
    {
        change = lspIncrementalChange(lsp, buf->lsp_sent_text,
                                      buf->lsp_sent_len, text, len);
        if (!change)
        {
            // Edits that cancel out (type, then delete) leave nothing to send.
            gfree(text);
            return;
        }
    }
    else
    {
        change = cJSON_CreateObject();
        cJSON_AddStringToObject(change, "text", text); // full-document sync
    }

    root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", "textDocument/didChange");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddNumberToObject(textDoc, "version", lspDocumentVersion(buf));
    cJSON_AddItemToObject(params, "textDocument", textDoc);

    changes = cJSON_CreateArray();
    cJSON_AddItemToArray(changes, change);
    cJSON_AddItemToObject(params, "contentChanges", changes);

    cJSON_AddItemToObject(root, "params", params);

    msg = cJSON_PrintUnformatted(root);
    lsp_send(lsp, msg);

    lspRememberSentText(lsp, buf, text);
    gfree(msg);
    cJSON_Delete(root);
}

void lspDidClose(LspClient* lsp, struct buffer_t* buf)
{
    char uri[PATH_MAX + 8];
    cJSON* root;
    cJSON* params;
    cJSON* textDoc;
    char* msg;
    if (!lsp || !buf)
        return;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", "textDocument/didClose");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);
    cJSON_AddItemToObject(root, "params", params);

    msg = cJSON_PrintUnformatted(root);
    lsp_send(lsp, msg);

    gfree(buf->lsp_sent_text);
    buf->lsp_sent_text = NULL;
    buf->lsp_sent_len = 0;

    gfree(msg);
    cJSON_Delete(root);
}
