#ifndef NARVAL_LSP_INTERNAL_H_
#define NARVAL_LSP_INTERNAL_H_

/**
 * @file lsp_internal.h
 * @brief What the files of the LSP client share among themselves.
 * @details The client is lsp_client.c (the server process, the framing of the
 * protocol, the dispatch of what the server sends, the debounces), lsp_sync.c
 * (didOpen, didChange, didClose, and the document, URI and position
 * conversions they need), lsp_requests.c (completion, definition, references,
 * hover, signature help, rename, code actions, formatting, and applying the
 * edits they return) and lsp_symbols.c (document and workspace symbols, inlay
 * hints, struct layout, macro expansion, the call hierarchy). The editor talks
 * to the client through completion.h; this header is for those four files, so
 * that a helper they share is declared once.
 */

#include "buffer/buffer_types.h"
#include "base/cJSON.h"
#include "lsp/lsp_types.h"

#include <stddef.h>

// ── lsp_client.c ─────────────────────────────────────────────────────────────
// Writes one JSON-RPC message (without its header) to the server's stdin.
void lsp_send(const LspClient *lsp, const char *json);
// Registers `callback` to run when the response to request `id` arrives.
void lsp_track_pending(LspClient *lsp, const int id, void (*callback)(LspClient*, const char*));
// The "id" of a JSON-RPC message, or -1 when it has none.
int lsp_message_id(const char *message_json);
// A message's JSON tree. While lspHandleMessage() dispatches a message, its
// handlers get the string, and this hands them the tree the dispatcher
// already parsed instead of parsing it again (a clangd reply for a big file
// is megabytes, and each extra parse was a visible stall). Any other string
// is parsed. Free it with lspMessageFree(), never cJSON_Delete().
cJSON *lspMessageParse(const char *json);
// Frees what lspMessageParse() returned (the dispatched tree is left for the
// dispatcher). Plain cJSON_Delete() for any other tree.
void lspMessageFree(cJSON *root);
// The diagnostics (a JSON array) the server last published for `uri`, or NULL.
const cJSON *lsp_cached_diagnostics(const char *uri);

// ── lsp_sync.c ───────────────────────────────────────────────────────────────
// Pushes `buf` to the server if it changed since the last sync.
void lsp_sync_if_dirty(LspClient *lsp, struct buffer_t *buf);
// The active pane's cursor, in 0-based screen coordinates: where a hover or
// signature popup anchors.
void lsp_cursor_screen_pos(int *x, int *y);
// A file's URI as sent to the server (file://, a third slash before a drive
// letter), and the local path a file:// URI from the server names (1 on
// success, 0 if it is not a file:// URI).
void lspPathToUri(const char *path, char *uri, const size_t uri_size);
int lspUriToPath(const char *uri, char *out, const size_t out_size);
// The URI of a buffer's file: 1 on success, 0 if it has no backing file.
int lspBufferUri(const struct buffer_t *buf, char *uri, size_t uri_size);
// The buffer_id of the open buffer a file:// URI names, or -1.
int lsp_find_buffer_id_by_uri(const char *uri);
// Reads an LSP Position ({"line": n, "character": n}): 0 if either field is
// missing, not a number or negative. `col` is in the server's units (see
// below), not a character index.
int lspReadPosition(const cJSON *pos, int *line, int *col);
// A server counts columns in UTF-8 bytes (when it agreed to utf-8 positions)
// or in UTF-16 code units; the editor counts characters. Every column sent to
// or read from a server goes through one of these, or lsp_highlight.c's
// lspUnitsToIndex() / lspIndexToUnits(). A line outside the buffer keeps the
// number as it is.
// The server's column for character `col` of row `line` of `buf`.
int lspServerColumn(const LspClient *lsp, const struct buffer_t *buf, int line, int col);
// The character index for the server's column `units` of row `line` of `buf`.
int lspBufferColumn(const LspClient *lsp, const struct buffer_t *buf, int line, int units);
// The same for a line held as UTF-8 text.
int lspTextColumn(const LspClient *lsp, const char *text, int units);
// The same for a file the server named, open or not.
int lspFileColumn(const LspClient *lsp, const char *path, int line, int units);
// Text of 0-based line `line` of `path`, galloc'd, or NULL. Taken from an open
// buffer of that file when there is one (it may hold unsaved changes the
// positions refer to), else read from disk.
char *lspLineText(const char *uri, const char *path, int line);

// ── lsp_requests.c ───────────────────────────────────────────────────────────
// Applies a WorkspaceEdit ("changes" and "documentChanges") across every
// affected buffer, opening the files that are not open yet. Nothing is saved.
// `lsp` is the server the edit came from: its columns are converted. Returns
// the number of documents touched.
int applyWorkspaceEdit(const LspClient *lsp, const cJSON *edit);
// The display text of a hover response's `result.contents` (a string, a
// MarkupContent, a MarkedString or an array of those: the first is shown).
const char *lsp_hover_contents_text(cJSON *contents);
// The code actions the last textDocument/codeAction answered with, and the
// server that sent them: applying one talks to that server.
extern cJSON *g_code_actions;
extern LspClient *g_code_actions_client;

#endif // NARVAL_LSP_INTERNAL_H_
