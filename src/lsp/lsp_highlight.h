#ifndef NARVAL_LSP_HIGHLIGHT_H_
#define NARVAL_LSP_HIGHLIGHT_H_

/**
 * @file lsp_highlight.h
 * @brief What a language server says about the names in a file: the other uses of the word under the cursor
 * (textDocument/documentHighlight) and the kind of each name (textDocument/semanticTokens).
 * @details Both are asked for in the background (lspHighlightTick(), from editorTick()) and kept on the buffer;
 * drawing never waits for the server. editorDrawPane() asks lspHighlightRowOverlay() what to change in a row
 * and applies it with lspHighlightApplyOverlay(), on the row as it is about to be printed.
 */

#include "lsp/lsp_types.h"
#include "buffer/buffer_types.h"
#include "base/cJSON.h"

// ── Positions ────────────────────────────────────────────────────────────────
// A server counts a row's columns in UTF-8 bytes (when it agreed to utf-8
// positions) or in UTF-16 code units; the editor in characters. These turn
// one into the other: the characters of `row` that end at or before `units`
// (a column inside a character counts the whole character), and the other way.
int lspUnitsToIndex(const Row *row, int units, int utf8);
int lspIndexToUnits(const Row *row, int index, int utf8);

// ── Capabilities ─────────────────────────────────────────────────────────────
// The semanticTokens entry of the client's textDocument capabilities, and
// the workspace one (refreshSupport). Both are new objects the caller owns.
cJSON *lspHighlightTokensCapabilities(void);
cJSON *lspHighlightWorkspaceCapabilities(void);
// Reads what the server's capabilities say about both features into lsp->hl,
// and forgets the requests that were in flight to it. Called for every
// initialize answer; `caps` may be NULL.
void lspHighlightReadCapabilities(LspClient *lsp, const cJSON *caps);
// The role a legend's token type is drawn in (LspTokenRole), by its name.
int lspTokenRoleForType(const char *name);
// workspace/semanticTokens/refresh: the server's view of the tokens changed
// (its configuration, a file it includes), so every buffer asks again.
void lspHighlightRefresh(LspClient *lsp);

// ── Answers ──────────────────────────────────────────────────────────────────
// Turns a semanticTokens "data" array (five numbers per token, positions
// relative to the one before) into tokens of `buf`, in characters, with
// the text's hash. Tokens with no role to draw in are left out unless
// deprecated. Returns how many (the array is *out's, galloc'd), or -1 on
// data that isn't an array of whole tokens.
int lspDecodeSemanticTokens(const LspHighlightCaps *caps, int utf8, const cJSON *data,
                            const Buffer *buf, LspToken **out);
// Turns a documentHighlight result (an array of ranges, each with a kind)
// into marks of `buf`: only the ranges within one row. -1 for anything
// else than an array; null is an empty array.
int lspDecodeHighlights(int utf8, const cJSON *result, const Buffer *buf, LspMark **out);

// ── Drawing ──────────────────────────────────────────────────────────────────
#define LSP_OVERLAY_MAX 192

typedef struct
{
    int start; // characters of the row, end excluded
    int end;
    unsigned char role; // LspTokenRole
    unsigned char strike;
} LspOverlayToken;

typedef struct
{
    int start;
    int end;
    int write;
} LspOverlayMark;

// What is drawn over one row's characters [first, end).
typedef struct
{
    LspOverlayToken tokens[LSP_OVERLAY_MAX]; // sorted, not overlapping
    int token_count;
    LspOverlayMark marks[LSP_OVERLAY_MAX];
    int mark_count;
} LspRowOverlay;

// Whether the active pane shows `buf`: the only buffer whose marks (the
// other uses of the word under the cursor) are drawn, in every pane showing it.
int lspHighlightMarksShown(const Buffer *buf);

// Fills `ov` with what the server says about the characters [first, end) of
// row `file_row`. Returns 0 when there is nothing to draw. Tokens answered
// for older text are used only where they still match (their text's hash).
// Marks are drawn when `marks` is set, and only while they are for the
// buffer's current text.
int lspHighlightRowOverlay(const Buffer *buf, int file_row, int first, int end, int marks,
                           LspRowOverlay *ov);

// Draws `ov` over a row already rendered for the screen (syntax colours,
// selection and inlay hints in it): tokens change the foreground, marks the
// background, deprecated names are struck through. `rendered` is the row as
// printed: from character `first` of it, after `lead_pad` blanks. Colours
// the row's own go back after each change: its background is `row_bg`
// (NULL for the terminal's) and its foreground the one the syntax
// highlighter last set. `hint_at` are the rendered-character indexes the
// `hint_n` inlay hints were put before, the text they added is left alone.
// `selected` skips the marks' background, which would hide the selection.
// Returns the new row (galloc'd, *out_len bytes, no terminator counted).
char *lspHighlightApplyOverlay(const char *rendered, int rendered_len, int first, int lead_pad,
                               const LspRowOverlay *ov, const int *hint_at, int hint_n,
                               const char *row_bg, int selected, int *out_len);

// ── Background work ──────────────────────────────────────────────────────────
// Asks for what the shown buffers need: the semantic tokens of each, once
// the server has the latest text, and the marks of the word the cursor has
// rested on. Called from editorTick().
void lspHighlightTick(void);
void lspHighlightFree(LspHighlightState *state);

#endif // NARVAL_LSP_HIGHLIGHT_H_
