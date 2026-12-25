/**
 * @file lsp_requests.c
 * @brief What the user asks the server, and what it answers
 * @details Completion, go to definition and references, hover, signature help, rename, code actions and
 * formatting: the request, the response handler, and applying the edits that come back (text edits
 * and workspace edits).
 */

#include "lsp/completion.h"
#include "lsp/word_completion.h"
#include "lsp/lsp_internal.h"
#include "builtins/builtins.h"
#include "buffer/snippet.h"
#include "base/debug_log.h"
#include "base/define.h"
#include "core/editor_op.h"
#include "base/galloc.h"
#include "ui/list_popup.h"
#include "lsp/lsp_ui.h"
#include "base/project_files.h"
#include "project/jumplist.h"
#include "project/project_search.h"
#include "ui/split_screen.h"
#include "buffer/syntax_highlighter.h"
#include "base/utf8.h"
#include "base/utils.h"
#include "base/cJSON.h"
#include "core/data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern EditorConfig E;

// ─── Response handlers ─────────────────────────────────────────────────────


/**
 * @brief The word before the cursor in the active buffer, as UTF-8: what
 * the completion list is filtered on. Same word lspAcceptCompletion()
 * replaces when an item has no range ('#' ends it, see there).
 */
void lspTypedWord(char *out, const size_t out_size)
{
    EditorPane *active = splitScreenGetActivePane();
    struct buffer_t *buf = bufferFindById(active->buffer_id);
    struct row_t *row;
    int start;
    int i;
    size_t n = 0;
    int k;
    out[0] = '\0';
    if (!buf || buf->y < 0 || buf->y >= buf->numrows)
        return;
    row = &buf->row[buf->y];
    start = buf->x > row->size ? row->size : buf->x;
    while (start > 0 && is_word_char(&row->characters[start - 1]) &&
           row->characters[start - 1].character[0] != '#')
        start--;
    for (i = start; i < buf->x && i < row->size; i++)
    {
        if (n + (size_t) row->characters[i].length >= out_size)
            break;
        for (k = 0; k < row->characters[i].length; k++)
            out[n++] = (char) row->characters[i].character[k];
    }
    out[n] = '\0';
}

static void lsp_on_completion_response(LspClient *lsp, const char *result_json)
{
    char typed[128];
    // A newer completion request may have been sent (and superseded this one)
    // while this response was in flight — e.g. the user kept typing. Drop
    // anything that isn't the response to the most recently sent request so
    // a slow/out-of-order reply can never clobber a fresher, still-pending one.
    cJSON *root = lspMessageParse(result_json);
    int id = -1;
    cJSON *id_item;
    if (root)
    {
        id_item = cJSON_GetObjectItem(root, "id");
        if (id_item && cJSON_IsNumber(id_item))
            id = id_item->valueint;
        lspMessageFree(root);
    }
    if (id != lsp->completion_latest_request_id)
    {
        appDebug("[LSP] dropping stale completion response id=%d (latest=%d)\n",
                 id, lsp->completion_latest_request_id);
        return;
    }

    // A late answer doesn't replace the words someone is already picking from:
    // ENTER would take another item than the one they chose.
    if (E.lsp_completion.visible && E.lsp_completion.words_only && E.lsp_completion.selected >= 0)
    {
        lsp->completion_requested = 0;
        return;
    }

    lspTypedWord(typed, sizeof(typed));
    lspParseCompletion(result_json, &E.lsp_completion,
                           lsp->completion_cursor_x, lsp->completion_cursor_y,
                           typed);
    // The words of the project fill what the server left of the popup (all
    // of it, when it answered with nothing).
    {
        EditorPane *active = splitScreenGetActivePane();
        wordCompletionFill(&E.lsp_completion, bufferFindById(active->buffer_id), typed);
    }
    lsp->completion_just_arrived = 1;
    lsp->completion_requested = 0;
}

/**
 * @brief Opens (if necessary) the buffer for a `file://...` URI, switches
 * the active pane to it, and moves the cursor to (line, character) —
 * shared by go-to-definition and, indirectly, by anything else that needs
 * to land the user somewhere the server pointed at.
 * @note LSP positions are UTF-16-code-unit based per spec; like the rest
 * of this codebase's LSP integration (see lspRequestDefinition's own
 * "character" already being sent as a plain index), they're treated as
 * plain character indices here too — correct for ASCII, an approximation
 * for the rest.
 */
static void lspJumpToUri(const char *uri, const int line, const int character)
{
    int buffer_id;
    Utf8Char *path;
    struct buffer_t *buf;
    char local[PATH_MAX];
    if (!lspUriToPath(uri, local, sizeof(local)))
        return; // not a local file — nothing this editor can open

    jumpPush(); // ALT-a comes back here
    buffer_id = lsp_find_buffer_id_by_uri(uri);
    if (buffer_id < 0)
    {
        path = stringToUtf8((unsigned char *) local);
        buffer_id = bufferCreate(path, READ_AND_WRITE, FILE_BUFF);
        gfree(path);
        if (buffer_id < 0)
        {
            editorSetStatusMessage("Couldn't open %s", local);
            return;
        }
    }
    else
    {
        bufferSwitch(buffer_id);
    }

    buf = bufferFindById(buffer_id);
    if (!buf) return;

    buf->y = (line < 0) ? 0 : (line >= buf->numrows ? (buf->numrows > 0 ? buf->numrows - 1 : 0) : line);
    buf->x = (character < 0) ? 0 : character;
    if (buf->numrows > 0 && buf->x > buf->row[buf->y].size)
        buf->x = buf->row[buf->y].size;
}

static void lsp_on_definition_response(LspClient *lsp, const char *result_json)
{
    cJSON *root;
    cJSON *result;
    cJSON *loc;
    int jumped;
    cJSON *uri_item;
    cJSON *range;
    cJSON *start;
    cJSON *line_item;
    cJSON *char_item;
    (void) lsp;
    root = lspMessageParse(result_json);
    if (!root) return;

    result = cJSON_GetObjectItem(root, "result");
    loc = NULL;
    if (result && cJSON_IsArray(result) && cJSON_GetArraySize(result) > 0)
        loc = cJSON_GetArrayItem(result, 0);
    else if (result && cJSON_IsObject(result))
        loc = result;

    jumped = 0;
    if (loc)
    {
        // Location has uri/range; LocationLink (what clangd actually sends)
        // has targetUri/targetRange instead.
        uri_item = cJSON_GetObjectItem(loc, "uri");
        range = cJSON_GetObjectItem(loc, "range");
        if (!uri_item) uri_item = cJSON_GetObjectItem(loc, "targetUri");
        if (!range) range = cJSON_GetObjectItem(loc, "targetRange");
        start = range ? cJSON_GetObjectItem(range, "start") : NULL;
        line_item = start ? cJSON_GetObjectItem(start, "line") : NULL;
        char_item = start ? cJSON_GetObjectItem(start, "character") : NULL;

        if (uri_item && cJSON_IsString(uri_item) && line_item && char_item)
        {
            lspJumpToUri(uri_item->valuestring, line_item->valueint, char_item->valueint);
            jumped = 1;
        }
    }
    if (!jumped)
        editorSetStatusMessage("No definition found");

    lspMessageFree(root);
}

// ─── References and the diagnostics list ───────────────────────────────────

/**
 * @brief Text of 0-based line `line` of `path`, galloc'd, or NULL. Taken
 * from an open buffer of that file when there is one (it may hold unsaved
 * changes the positions refer to), else read from disk.
 */
static char *lsp_line_text(const char *uri, const char *path, const int line)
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

static void lsp_on_references_response(LspClient *lsp, const char *result_json)
{
    cJSON *root;
    cJSON *result;
    cJSON *loc;
    cJSON *uri_item;
    cJSON *start;
    cJSON *line_item;
    cJSON *char_item;
    SearchLocation *locs;
    char (*paths)[PATH_MAX];
    char **texts;
    char title[64];
    int n;
    int count = 0;
    int i;
    (void) lsp;
    root = lspMessageParse(result_json);
    if (!root) return;

    result = cJSON_GetObjectItem(root, "result");
    n = (result && cJSON_IsArray(result)) ? cJSON_GetArraySize(result) : 0;
    if (n == 0)
    {
        editorSetStatusMessage("No references found");
        lspMessageFree(root);
        return;
    }

    locs = gcalloc((size_t) n, sizeof(SearchLocation));
    paths = gcalloc((size_t) n, sizeof(*paths));
    texts = gcalloc((size_t) n, sizeof(char *));
    if (!locs || !paths || !texts)
    {
        gfree(locs);
        gfree(paths);
        gfree(texts);
        lspMessageFree(root);
        return;
    }

    for (i = 0; i < n; i++)
    {
        loc = cJSON_GetArrayItem(result, i);
        uri_item = cJSON_GetObjectItem(loc, "uri");
        start = cJSON_GetObjectItem(cJSON_GetObjectItem(loc, "range"), "start");
        line_item = start ? cJSON_GetObjectItem(start, "line") : NULL;
        char_item = start ? cJSON_GetObjectItem(start, "character") : NULL;
        if (!uri_item || !cJSON_IsString(uri_item) || !line_item ||
            !lspUriToPath(uri_item->valuestring, paths[count], sizeof(paths[count])))
            continue;
        texts[count] = lsp_line_text(uri_item->valuestring, paths[count], line_item->valueint);
        locs[count].abs_path = paths[count];
        locs[count].line = line_item->valueint + 1;
        locs[count].col = char_item ? char_item->valueint : 0;
        locs[count].text = texts[count];
        count++;
    }

    snprintf(title, sizeof(title), "%d reference%s", count, count == 1 ? "" : "s");
    if (count > 0)
    {
        projectSearchShowLocations(title, locs, count);
        editorSetStatusMessage("%s - ENTER to jump", title);
    }
    else
        editorSetStatusMessage("No references in local files");

    for (i = 0; i < count; i++)
        gfree(texts[i]);
    gfree(texts);
    gfree(paths);
    gfree(locs);
    lspMessageFree(root);
}

void lspShowDiagnosticsList(void)
{
    DiagnosticList *diags = &E.lsp_diagnostics;
    SearchLocation *locs;
    char **paths;
    char **texts;
    struct buffer_t *buf;
    static const char *const severity[] = {"", "error", "warning", "info", "hint"};
    char title[64];
    char text[320];
    int errors = 0;
    int count = 0;
    int i;

    if (diags->count == 0)
    {
        editorSetStatusMessage("No diagnostics");
        return;
    }
    locs = gcalloc((size_t) diags->count, sizeof(SearchLocation));
    paths = gcalloc((size_t) diags->count, sizeof(char *));
    texts = gcalloc((size_t) diags->count, sizeof(char *));
    if (!locs || !paths || !texts)
    {
        gfree(locs);
        gfree(paths);
        gfree(texts);
        return;
    }

    for (i = 0; i < diags->count; i++)
    {
        buf = bufferFindById(diags->entries[i].buffer_id);
        if (!buf || buf->type != FILE_BUFF || !buf->fullname)
            continue;
        paths[count] = (char *) utf8ToString(buf->fullname);
        snprintf(text, sizeof(text), "%s: %s",
                 (diags->entries[i].severity >= DIAG_ERROR &&
                  diags->entries[i].severity <= DIAG_HINT)
                     ? severity[diags->entries[i].severity]
                     : "note",
                 diags->entries[i].message);
        texts[count] = utilStrdup(text);
        if (!paths[count] || !texts[count])
        {
            gfree(paths[count]);
            gfree(texts[count]);
            continue;
        }
        if (diags->entries[i].severity == DIAG_ERROR)
            errors++;
        locs[count].abs_path = paths[count];
        locs[count].line = diags->entries[i].line + 1;
        locs[count].col = diags->entries[i].col_start;
        locs[count].text = texts[count];
        count++;
    }

    snprintf(title, sizeof(title), "%d diagnostic%s (%d error%s)", count,
             count == 1 ? "" : "s", errors, errors == 1 ? "" : "s");
    if (count > 0)
    {
        projectSearchShowLocations(title, locs, count);
        editorSetStatusMessage("%s - ENTER to jump", title);
    }
    else
        editorSetStatusMessage("No diagnostics");

    for (i = 0; i < count; i++)
    {
        gfree(paths[i]);
        gfree(texts[i]);
    }
    gfree(paths);
    gfree(texts);
    gfree(locs);
}

/**
 * @brief Extracts the display text from a hover response's
 * `result.contents`, which per spec may be a plain string, a
 * {kind,value} MarkupContent, a single MarkedString, or an array of any
 * of those — of which the first is shown.
 */
const char *lsp_hover_contents_text(cJSON *contents)
{
    cJSON *value;
    if (!contents) return NULL;
    if (cJSON_IsString(contents)) return contents->valuestring;
    if (cJSON_IsArray(contents) && cJSON_GetArraySize(contents) > 0)
        return lsp_hover_contents_text(cJSON_GetArrayItem(contents, 0));
    if (cJSON_IsObject(contents))
    {
        value = cJSON_GetObjectItem(contents, "value");
        if (value && cJSON_IsString(value)) return value->valuestring;
    }
    return NULL;
}

static void lsp_on_hover_response(LspClient *lsp, const char *result_json)
{
    cJSON *root;
    cJSON *result;
    cJSON *contents;
    const char *text;
    int x;
    int y;
    (void) lsp;
    root = lspMessageParse(result_json);
    if (!root) return;

    result = cJSON_GetObjectItem(root, "result");
    contents = (result && cJSON_IsObject(result)) ? cJSON_GetObjectItem(result, "contents") : NULL;
    text = lsp_hover_contents_text(contents);

    if (text && text[0])
    {
        lsp_cursor_screen_pos(&x, &y);
        lspUiSetInfo(&E.lsp_info, LSP_INFO_HOVER, text, x, y);
    }
    if (!text || !text[0] || !E.lsp_info.visible)
        editorSetStatusMessage("No hover info");
    lspMessageFree(root);
}

/**
 * @brief Shows result.signatures[activeSignature] above the cursor, its
 * active parameter highlighted. A null result means the cursor has left
 * the call, so an open signature popup closes.
 */
static void lsp_on_signature_help_response(LspClient *lsp, const char *result_json)
{
    cJSON *root;
    cJSON *result;
    cJSON *signatures;
    cJSON *sig;
    cJSON *label;
    cJSON *params;
    cJSON *param;
    cJSON *param_label;
    cJSON *doc;
    cJSON *active_item;
    const char *doc_text;
    char *text;
    size_t text_len;
    int active_sig;
    int active_param;
    int hl_start;
    int hl_end;
    const char *found;
    int x;
    int y;
    (void) lsp;
    root = lspMessageParse(result_json);
    if (!root) return;

    result = cJSON_GetObjectItem(root, "result");
    signatures = (result && cJSON_IsObject(result)) ? cJSON_GetObjectItem(result, "signatures") : NULL;
    if (!signatures || !cJSON_IsArray(signatures) || cJSON_GetArraySize(signatures) == 0)
    {
        if (E.lsp_info.kind == LSP_INFO_SIGNATURE)
            E.lsp_info.visible = 0;
        lspMessageFree(root);
        return;
    }

    active_item = cJSON_GetObjectItem(result, "activeSignature");
    active_sig = (active_item && cJSON_IsNumber(active_item)) ? active_item->valueint : 0;
    if (active_sig < 0 || active_sig >= cJSON_GetArraySize(signatures)) active_sig = 0;
    sig = cJSON_GetArrayItem(signatures, active_sig);
    label = cJSON_GetObjectItem(sig, "label");
    if (!label || !cJSON_IsString(label))
    {
        lspMessageFree(root);
        return;
    }

    // A signature's own activeParameter wins over the response-wide one.
    active_item = cJSON_GetObjectItem(sig, "activeParameter");
    if (!active_item) active_item = cJSON_GetObjectItem(result, "activeParameter");
    active_param = (active_item && cJSON_IsNumber(active_item)) ? active_item->valueint : -1;

    // ParameterInformation.label is either a substring of the signature
    // label or, with labelOffsetSupport, its [start, end) offsets.
    hl_start = hl_end = 0;
    params = cJSON_GetObjectItem(sig, "parameters");
    param = (params && active_param >= 0) ? cJSON_GetArrayItem(params, active_param) : NULL;
    param_label = param ? cJSON_GetObjectItem(param, "label") : NULL;
    if (param_label && cJSON_IsArray(param_label) && cJSON_GetArraySize(param_label) == 2)
    {
        hl_start = cJSON_GetArrayItem(param_label, 0)->valueint;
        hl_end = cJSON_GetArrayItem(param_label, 1)->valueint;
    }
    else if (param_label && cJSON_IsString(param_label) && param_label->valuestring[0])
    {
        found = strstr(label->valuestring, param_label->valuestring);
        if (found)
        {
            hl_start = (int) (found - label->valuestring);
            hl_end = hl_start + (int) strlen(param_label->valuestring);
        }
    }

    doc = cJSON_GetObjectItem(sig, "documentation");
    doc_text = lsp_hover_contents_text(doc);
    text_len = strlen(label->valuestring) + (doc_text ? strlen(doc_text) : 0) + 3;
    text = galloc(text_len);
    if (!text)
    {
        lspMessageFree(root);
        return;
    }
    snprintf(text, text_len, "%s%s%s", label->valuestring,
             doc_text ? "\n\n" : "", doc_text ? doc_text : "");

    lsp_cursor_screen_pos(&x, &y);
    lspUiSetInfo(&E.lsp_info, LSP_INFO_SIGNATURE, text, x, y - 1);
    if (E.lsp_info.count > 0 && hl_end > hl_start &&
        hl_end <= (int) strlen(E.lsp_info.lines[0]))
    {
        E.lsp_info.hl_line = 0;
        E.lsp_info.hl_start = hl_start;
        E.lsp_info.hl_end = hl_end;
    }

    gfree(text);
    lspMessageFree(root);
}

// One flattened, sortable TextEdit — see applyTextEditsToUri().
typedef struct
{
    int start_line, start_col, end_line, end_col;
    char *new_text; // owned, freed after applying
} FlatTextEdit;

static int flatTextEditCmpDescending(const void *a, const void *b)
{
    const FlatTextEdit *ea = a, *eb = b;
    if (ea->start_line != eb->start_line) return eb->start_line - ea->start_line;
    return eb->start_col - ea->start_col;
}

/**
 * @brief Applies one file's worth of LSP TextEdit[] to the (opened if
 * necessary) buffer for `uri`. Edits are applied from the end of the
 * document backward (descending start position) so applying one never
 * shifts the coordinates an earlier-in-the-array edit was written
 * against — LSP TextEdits within one array are always relative to the
 * original, unedited document.
 */
static void applyTextEditsToUri(const char *uri, const cJSON *edits_array)
{
    int count;
    FlatTextEdit *edits;
    int n;
    int i;
    cJSON *e;
    cJSON *range;
    cJSON *new_text;
    cJSON *start;
    cJSON *end;
    int buffer_id;
    Utf8Char *path;
    struct buffer_t *buf;
    char local[PATH_MAX];
    if (!lspUriToPath(uri, local, sizeof(local))) return;
    count = cJSON_GetArraySize(edits_array);
    if (count <= 0) return;

    edits = gcalloc((size_t) count, sizeof(FlatTextEdit));
    if (!edits) return;
    n = 0;
    for (i = 0; i < count; i++)
    {
        e = cJSON_GetArrayItem(edits_array, i);
        range = cJSON_GetObjectItem(e, "range");
        new_text = cJSON_GetObjectItem(e, "newText");
        start = range ? cJSON_GetObjectItem(range, "start") : NULL;
        end = range ? cJSON_GetObjectItem(range, "end") : NULL;
        if (!start || !end || !new_text || !cJSON_IsString(new_text)) continue;
        if (!lspReadPosition(start, &edits[n].start_line, &edits[n].start_col) ||
            !lspReadPosition(end, &edits[n].end_line, &edits[n].end_col))
            continue;
        edits[n].new_text = utilStrdup(new_text->valuestring);
        n++;
    }
    qsort(edits, (size_t) n, sizeof(FlatTextEdit), flatTextEditCmpDescending);

    buffer_id = lsp_find_buffer_id_by_uri(uri);
    if (buffer_id < 0)
    {
        path = stringToUtf8((unsigned char *) local);
        buffer_id = bufferCreate(path, READ_AND_WRITE, FILE_BUFF);
        gfree(path);
    }
    buf = bufferFindById(buffer_id);
    if (buf)
    {
        for (i = 0; i < n; i++)
            bufferApplyTextEdit(buf, edits[i].start_line, edits[i].start_col,
                                edits[i].end_line, edits[i].end_col, edits[i].new_text);
    }

    for (i = 0; i < n; i++) gfree(edits[i].new_text);
    gfree(edits);
}

/**
 * @brief Applies a WorkspaceEdit — both its "changes" ({uri: TextEdit[]})
 * and its "documentChanges" (TextDocumentEdit[]) shapes — across every
 * affected buffer, opening files that aren't open yet. Nothing is saved.
 * @return the number of documents touched.
 */
int applyWorkspaceEdit(const cJSON *edit)
{
    int files_touched;
    cJSON *changes;
    cJSON *edits_array;
    cJSON *document_changes;
    cJSON *entry;
    cJSON *text_doc;
    cJSON *uri_item;
    files_touched = 0;
    if (!edit || !cJSON_IsObject(edit))
        return 0;

    changes = cJSON_GetObjectItem(edit, "changes");
    if (changes)
    {
        // cJSON objects are linked lists of (string key, value) pairs —
        // iterating like this hits the URI keys directly, no key
        // enumeration API needed.
        for (edits_array = changes->child; edits_array; edits_array = edits_array->next)
        {
            applyTextEditsToUri(edits_array->string, edits_array);
            files_touched++;
        }
    }

    document_changes = cJSON_GetObjectItem(edit, "documentChanges");
    if (document_changes && cJSON_IsArray(document_changes))
    {
        cJSON_ArrayForEach(entry, document_changes)
        {
            // Create/rename/delete-file operations carry no "edits".
            text_doc = cJSON_GetObjectItem(entry, "textDocument");
            uri_item = text_doc ? cJSON_GetObjectItem(text_doc, "uri") : NULL;
            edits_array = cJSON_GetObjectItem(entry, "edits");
            if (uri_item && cJSON_IsString(uri_item) && edits_array)
            {
                applyTextEditsToUri(uri_item->valuestring, edits_array);
                files_touched++;
            }
        }
    }
    return files_touched;
}

static void lsp_on_rename_response(LspClient *lsp, const char *result_json)
{
    cJSON *root;
    cJSON *result;
    int files_touched;
    (void) lsp;
    root = lspMessageParse(result_json);
    if (!root) return;

    result = cJSON_GetObjectItem(root, "result");
    if (!result)
    {
        editorSetStatusMessage("Rename failed (no response from server)");
        lspMessageFree(root);
        return;
    }

    files_touched = applyWorkspaceEdit(result);
    if (files_touched > 0)
        editorSetStatusMessage("Renamed — %d file%s touched (review and save)",
                               files_touched, files_touched == 1 ? "" : "s");
    else
        editorSetStatusMessage("Rename: nothing to change");

    lspMessageFree(root);
}

// ─── Code actions ──────────────────────────────────────────────────────────

// The last textDocument/codeAction result (an array of Command |
// CodeAction), kept until the user picks one from the popup.
cJSON *g_code_actions = NULL;

// The server that sent them: applying one talks to that server, whatever
// buffer is active by the time the user picks.
LspClient *g_code_actions_client = NULL;

static void lsp_on_execute_command_response(LspClient *lsp, const char *result_json)
{
    cJSON *root;
    cJSON *error;
    cJSON *message;
    (void) lsp;
    root = lspMessageParse(result_json);
    if (!root) return;
    error = cJSON_GetObjectItem(root, "error");
    message = error ? cJSON_GetObjectItem(error, "message") : NULL;
    if (message && cJSON_IsString(message))
        editorSetStatusMessage("Code action failed: %s", message->valuestring);
    lspMessageFree(root);
}

/**
 * @brief workspace/executeCommand for a Command {title, command,
 * arguments}. The server answers by sending us a workspace/applyEdit
 * request — see lsp_handle_server_request().
 */
static void lsp_execute_command(LspClient *lsp, const cJSON *command)
{
    cJSON *name;
    cJSON *arguments;
    cJSON *req;
    cJSON *params;
    char *msg;
    int req_id;
    name = cJSON_GetObjectItem(command, "command");
    if (!name || !cJSON_IsString(name))
        return;
    arguments = cJSON_GetObjectItem(command, "arguments");

    req_id = lsp->next_id++;
    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "workspace/executeCommand");
    params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "command", name->valuestring);
    if (arguments)
        cJSON_AddItemToObject(params, "arguments", cJSON_Duplicate(arguments, 1));
    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_track_pending(lsp, req_id, lsp_on_execute_command_response);
    gfree(msg);
    cJSON_Delete(req);
}

void lspApplyCodeAction(LspClient *lsp, const int index)
{
    cJSON *action;
    cJSON *edit;
    cJSON *command;
    if (!lsp)
        lsp = g_code_actions_client;
    if (!lsp || lsp->state != LSP_READY || !g_code_actions)
        return;
    action = cJSON_GetArrayItem(g_code_actions, index);
    if (!action)
        return;

    command = cJSON_GetObjectItem(action, "command");
    if (command && cJSON_IsString(command))
    {
        // A bare Command — the whole item is the command.
        lsp_execute_command(lsp, action);
    }
    else
    {
        // A CodeAction: its edit first, then its command, if any (spec order).
        edit = cJSON_GetObjectItem(action, "edit");
        if (edit)
            applyWorkspaceEdit(edit);
        if (command && cJSON_IsObject(command))
            lsp_execute_command(lsp, command);
    }

    cJSON_Delete(g_code_actions);
    g_code_actions = NULL;
}

static void lsp_on_code_action_response(LspClient *lsp, const char *result_json)
{
    cJSON *root;
    cJSON *result;
    cJSON *title;
    Lisp items;
    int i;
    root = lspMessageParse(result_json);
    if (!root) return;

    result = cJSON_GetObjectItem(root, "result");
    if (!result || !cJSON_IsArray(result) || cJSON_GetArraySize(result) == 0)
    {
        editorSetStatusMessage("No code actions here");
        lspMessageFree(root);
        return;
    }

    cJSON_Delete(g_code_actions);
    // A copy: the reply's tree is gone once it has been handled
    // (base/json_arena.h), and the actions are applied later.
    g_code_actions = cJSON_Duplicate(cJSON_GetObjectItem(root, "result"), 1);
    g_code_actions_client = lsp;

    // (title . index) pairs, built back to front so they keep the
    // server's order — clangd lists quick fixes before refactorings.
    items = lisp_null();
    for (i = cJSON_GetArraySize(g_code_actions) - 1; i >= 0; i--)
    {
        title = cJSON_GetObjectItem(cJSON_GetArrayItem(g_code_actions, i), "title");
        items = lisp_cons(lisp_cons(lisp_make_string2(
                                        (title && cJSON_IsString(title)) ? title->valuestring : "?",
                                        E.ctx),
                                    lisp_make_int(i), E.ctx),
                          items, E.ctx);
    }
    listPopupOpen("Code actions", items, lisp_make_func(lspApplyCodeAction_L), lisp_null(), 0);
    lspMessageFree(root);
}

static struct buffer_t *g_format_target_buf = NULL;

static void lsp_on_formatting_response(LspClient *lsp, const char *result_json)
{
    cJSON *root;
    cJSON *result;
    int count;
    FlatTextEdit *edits;
    int n;
    int i;
    cJSON *e;
    cJSON *range;
    cJSON *new_text;
    cJSON *start;
    cJSON *end;
    (void) lsp;
    root = lspMessageParse(result_json);
    if (!root) return;

    result = cJSON_GetObjectItem(root, "result");
    if (result && cJSON_IsArray(result) && g_format_target_buf)
    {
        count = cJSON_GetArraySize(result);
        edits = count > 0 ? gcalloc((size_t) count, sizeof(FlatTextEdit)) : NULL;
        n = 0;
        if (edits)
        {
            for (i = 0; i < count; i++)
            {
                e = cJSON_GetArrayItem(result, i);
                range = cJSON_GetObjectItem(e, "range");
                new_text = cJSON_GetObjectItem(e, "newText");
                start = range ? cJSON_GetObjectItem(range, "start") : NULL;
                end = range ? cJSON_GetObjectItem(range, "end") : NULL;
                if (!start || !end || !new_text || !cJSON_IsString(new_text)) continue;
                if (!lspReadPosition(start, &edits[n].start_line, &edits[n].start_col) ||
                    !lspReadPosition(end, &edits[n].end_line, &edits[n].end_col))
                    continue;
                edits[n].new_text = utilStrdup(new_text->valuestring);
                n++;
            }
            qsort(edits, (size_t) n, sizeof(FlatTextEdit), flatTextEditCmpDescending);
            for (i = 0; i < n; i++)
                bufferApplyTextEdit(g_format_target_buf, edits[i].start_line, edits[i].start_col,
                                    edits[i].end_line, edits[i].end_col, edits[i].new_text);
            for (i = 0; i < n; i++) gfree(edits[i].new_text);
            gfree(edits);
        }
    }
    g_format_target_buf = NULL;
    lspMessageFree(root);
}

void lspRequestCompletion(LspClient *lsp, const struct buffer_t *buf,
                          const int line, const int col,
                          const int screen_x, const int screen_y)
{
    char uri[PATH_MAX + 8];
    int req_id;
    cJSON* req;
    cJSON* params;
    cJSON* td;
    cJSON* position;
    char* msg;
    if (!lsp || lsp->state != LSP_READY) return;

    lsp->completion_cursor_x = screen_x;
    lsp->completion_cursor_y = screen_y;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    req_id = lsp->next_id++;

    req = cJSON_CreateObject();
    params = cJSON_CreateObject();
    td = cJSON_CreateObject();
    position = cJSON_CreateObject();

    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "textDocument/completion");

    cJSON_AddStringToObject(td, "uri", uri);

    // `col` here is a raw index into row->characters[] — valid directly as
    // an LSP "character" position IF the server accepted our utf-8
    // positionEncoding capability. If it didn't (older clangd), this needs
    // a UTF-8 -> UTF-16 code-unit conversion instead — flagging this as a
    // thing to verify once you can see completions actually land in the
    // right place for lines containing multi-byte characters.
    cJSON_AddNumberToObject(position, "line", line);
    cJSON_AddNumberToObject(position, "character", col);
    cJSON_AddItemToObject(params, "position", position);

    cJSON_AddItemToObject(params, "textDocument", td);
    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_track_pending(lsp, req_id, lsp_on_completion_response);
    lsp->completion_requested = 1;
    lsp->completion_latest_request_id = req_id;

    cJSON_Delete(req);
    gfree(msg);
}

void lspRequestDefinition(LspClient *lsp, struct buffer_t *buf,
                          const int line, const int col)
{
    char uri[PATH_MAX + 8];
    int req_id;
    cJSON* req;
    cJSON* params;
    cJSON* textDoc;
    cJSON* position;
    char* msg;
    if (!lsp || lsp->state != LSP_READY || !buf)
        return;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    lsp_sync_if_dirty(lsp, buf);

    req_id = lsp->next_id++;

    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "textDocument/definition");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);

    position = cJSON_CreateObject();
    cJSON_AddNumberToObject(position, "line", line);
    cJSON_AddNumberToObject(position, "character", col);
    cJSON_AddItemToObject(params, "position", position);

    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_track_pending(lsp, req_id, lsp_on_definition_response);

    gfree(msg);
    cJSON_Delete(req);
}

void lspRequestReferences(LspClient *lsp, struct buffer_t *buf, const int line, const int col)
{
    char uri[PATH_MAX + 8];
    int req_id;
    cJSON* req;
    cJSON* params;
    cJSON* textDoc;
    cJSON* position;
    cJSON* context;
    char* msg;
    if (!lsp || lsp->state != LSP_READY || !buf)
        return;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    lsp_sync_if_dirty(lsp, buf);

    req_id = lsp->next_id++;

    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "textDocument/references");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);

    position = cJSON_CreateObject();
    cJSON_AddNumberToObject(position, "line", line);
    cJSON_AddNumberToObject(position, "character", col);
    cJSON_AddItemToObject(params, "position", position);

    // The declaration too: it's usually the first place one wants to see.
    context = cJSON_CreateObject();
    cJSON_AddBoolToObject(context, "includeDeclaration", 1);
    cJSON_AddItemToObject(params, "context", context);

    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_track_pending(lsp, req_id, lsp_on_references_response);

    gfree(msg);
    cJSON_Delete(req);
}

void lspRequestHover(LspClient *lsp, struct buffer_t *buf, const int line, const int col)
{
    char uri[PATH_MAX + 8];
    int req_id;
    cJSON* req;
    cJSON* params;
    cJSON* textDoc;
    cJSON* position;
    char* msg;
    if (!lsp || lsp->state != LSP_READY || !buf)
        return;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    lsp_sync_if_dirty(lsp, buf);

    req_id = lsp->next_id++;

    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "textDocument/hover");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);

    position = cJSON_CreateObject();
    cJSON_AddNumberToObject(position, "line", line);
    cJSON_AddNumberToObject(position, "character", col);
    cJSON_AddItemToObject(params, "position", position);

    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_track_pending(lsp, req_id, lsp_on_hover_response);

    gfree(msg);
    cJSON_Delete(req);
}

void lspRequestSignatureHelp(LspClient *lsp, struct buffer_t *buf, const int line, const int col)
{
    char uri[PATH_MAX + 8];
    int req_id;
    cJSON* req;
    cJSON* params;
    cJSON* textDoc;
    cJSON* position;
    char* msg;
    if (!lsp || lsp->state != LSP_READY || !buf)
        return;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    // Usually fired right after "(" or "," was typed: the server has to
    // see that keystroke to know which call and argument the cursor is in.
    lsp_sync_if_dirty(lsp, buf);

    req_id = lsp->next_id++;

    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "textDocument/signatureHelp");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);

    position = cJSON_CreateObject();
    cJSON_AddNumberToObject(position, "line", line);
    cJSON_AddNumberToObject(position, "character", col);
    cJSON_AddItemToObject(params, "position", position);

    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_track_pending(lsp, req_id, lsp_on_signature_help_response);

    gfree(msg);
    cJSON_Delete(req);
}

void lspRequestCodeAction(LspClient *lsp, struct buffer_t *buf, const int line, const int col)
{
    char uri[PATH_MAX + 8];
    int req_id;
    cJSON* req;
    cJSON* params;
    cJSON* textDoc;
    cJSON* range;
    cJSON* pos;
    cJSON* context;
    cJSON* diags;
    const cJSON* cached;
    const cJSON* d;
    cJSON* d_range;
    cJSON* d_start;
    cJSON* d_end;
    cJSON* d_line;
    int start_line;
    int end_line;
    char* msg;
    if (!lsp || lsp->state != LSP_READY || !buf)
        return;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    lsp_sync_if_dirty(lsp, buf);

    req_id = lsp->next_id++;

    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "textDocument/codeAction");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);

    // An empty range at the cursor: refactorings (clangd's tweaks) are
    // offered for what the cursor is on, and a whole-line range is a
    // selection most of them refuse. Quick fixes don't depend on it —
    // they come from the diagnostics in the context below.
    range = cJSON_CreateObject();
    pos = cJSON_CreateObject();
    cJSON_AddNumberToObject(pos, "line", line);
    cJSON_AddNumberToObject(pos, "character", col);
    cJSON_AddItemToObject(range, "start", pos);
    pos = cJSON_CreateObject();
    cJSON_AddNumberToObject(pos, "line", line);
    cJSON_AddNumberToObject(pos, "character", col);
    cJSON_AddItemToObject(range, "end", pos);
    cJSON_AddItemToObject(params, "range", range);

    // Quick fixes are only offered for the diagnostics passed back here,
    // so hand over every published one that touches the cursor's line,
    // verbatim — a fix is usually wanted for "the error on this line",
    // wherever on it the cursor happens to be.
    diags = cJSON_CreateArray();
    cached = lsp_cached_diagnostics(uri);
    if (cached && cJSON_IsArray(cached))
    {
        cJSON_ArrayForEach(d, cached)
        {
            d_range = cJSON_GetObjectItem(d, "range");
            d_start = d_range ? cJSON_GetObjectItem(d_range, "start") : NULL;
            d_end = d_range ? cJSON_GetObjectItem(d_range, "end") : NULL;
            d_line = d_start ? cJSON_GetObjectItem(d_start, "line") : NULL;
            if (!d_line) continue;
            start_line = d_line->valueint;
            d_line = d_end ? cJSON_GetObjectItem(d_end, "line") : NULL;
            end_line = d_line ? d_line->valueint : start_line;
            if (start_line <= line && line <= end_line)
                cJSON_AddItemToArray(diags, cJSON_Duplicate(d, 1));
        }
    }
    context = cJSON_CreateObject();
    cJSON_AddItemToObject(context, "diagnostics", diags);
    cJSON_AddItemToObject(params, "context", context);

    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_track_pending(lsp, req_id, lsp_on_code_action_response);

    gfree(msg);
    cJSON_Delete(req);
}

/**
 * @brief Inserts the chosen completion over what's already typed.
 * @details The server's textEdit range starts where the word being
 * completed starts, which is the only reliable way to know how much of it
 * is already in the buffer: with fuzzy matching, "prf" completes to
 * "printf", so skipping strlen("prf") bytes of the insert text — what this
 * used to do — produced "prfntf". The range was computed when the request
 * went out; anything typed since then sits between its end and the
 * cursor, so the replacement runs up to the cursor (or past it, for an
 * InsertReplaceEdit's "replace" range covering the rest of the word).
 */
void lspAcceptCompletion(struct buffer_t *buf, const CompletionItem *item)
{
    Row *row;
    int start_col;
    int end_col;
    if (!buf || !item || buf->y < 0 || buf->y >= buf->numrows)
        return;
    row = &buf->row[buf->y];
    end_col = buf->x;

    if (item->has_edit && item->edit_line == buf->y && item->edit_start_col <= buf->x)
    {
        start_col = item->edit_start_col;
        if (item->edit_end_col > end_col)
            end_col = item->edit_end_col;
    }
    else
    {
        // No range from the server: replace the word before the cursor.
        // is_word_char() counts '#' as a word char (for "#include"
        // highlighting), but a preprocessor completion's text never
        // includes it — stop right after one.
        start_col = buf->x;
        while (start_col > 0 &&
               is_word_char(&row->characters[start_col - 1]) &&
               row->characters[start_col - 1].character[0] != '#')
            start_col--;
    }
    if (end_col > row->size)
        end_col = row->size;

    if (item->snippet && snippetInsert(buf, buf->y, start_col, buf->y, end_col, item->insertText))
        return; // inserted with its tab stops: the cursor is on the first one
    bufferApplyTextEdit(buf, buf->y, start_col, buf->y, end_col, item->insertText);
}

void lspRequestRename(LspClient *lsp, struct buffer_t *buf, const int line, const int col,
                      const char *new_name)
{
    char uri[PATH_MAX + 8];
    int req_id;
    cJSON* req;
    cJSON* params;
    cJSON* textDoc;
    cJSON* position;
    char* msg;
    if (!lsp || lsp->state != LSP_READY || !buf)
        return;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    req_id = lsp->next_id++;

    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "textDocument/rename");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);

    position = cJSON_CreateObject();
    cJSON_AddNumberToObject(position, "line", line);
    cJSON_AddNumberToObject(position, "character", col);
    cJSON_AddItemToObject(params, "position", position);
    cJSON_AddStringToObject(params, "newName", new_name);

    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    lsp_track_pending(lsp, req_id, lsp_on_rename_response);
    lspAwaitResponse(lsp, req_id, 3000);

    gfree(msg);
    cJSON_Delete(req);
}

void lspRequestFormatting(LspClient *lsp, struct buffer_t *buf)
{
    char uri[PATH_MAX + 8];
    int req_id;
    cJSON* req;
    cJSON* params;
    cJSON* textDoc;
    cJSON* options;
    char* msg;
    if (!lsp || lsp->state != LSP_READY || !buf)
        return;

    if (!lspBufferUri(buf, uri, sizeof(uri)))
        return;

    // The server computes edit ranges against ITS copy of the document, and
    // ours is only pushed on the completion debounce — so without an
    // explicit resync here, any edit made since the last completion request
    // leaves the server formatting stale text, and the returned ranges then
    // land at the wrong offsets in our buffer.
    lspDidChange(lsp, buf);

    req_id = lsp->next_id++;

    req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", req_id);
    cJSON_AddStringToObject(req, "method", "textDocument/formatting");

    params = cJSON_CreateObject();
    textDoc = cJSON_CreateObject();
    cJSON_AddStringToObject(textDoc, "uri", uri);
    cJSON_AddItemToObject(params, "textDocument", textDoc);

    options = cJSON_CreateObject();
    cJSON_AddNumberToObject(options, "tabSize", E.constantes.TAB_LENGTH);
    cJSON_AddBoolToObject(options, "insertSpaces", !bufferUsesTabs(buf));
    cJSON_AddItemToObject(params, "options", options);

    cJSON_AddItemToObject(req, "params", params);

    msg = cJSON_PrintUnformatted(req);
    lsp_send(lsp, msg);
    g_format_target_buf = buf;
    lsp_track_pending(lsp, req_id, lsp_on_formatting_response);
    if (!lspAwaitResponse(lsp, req_id, 3000))
    {
        // Timed out. Clear the target so a late reply — arriving from the
        // normal run-loop poll, by which point the buffer may have been
        // edited further or closed outright — can't apply edits computed
        // for a document state that no longer exists.
        g_format_target_buf = NULL;
        editorSetStatusMessage("Formatting timed out");
    }

    gfree(msg);
    cJSON_Delete(req);
}

void lspGotoLocation(const char *path, const int line, const int col)
{
    jumpPush(); // ALT-a comes back here
    jumpGoto(path, line, col);
}
