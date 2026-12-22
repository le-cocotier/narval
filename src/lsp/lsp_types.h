#ifndef NARVAL_LSP_TYPES_H_
#define NARVAL_LSP_TYPES_H_

/**
 * @file lsp_types.h
 * @brief The language-server client and what it feeds the screen: client state, completion, diagnostics, hover, symbols.
 * @details struct lsp_client_t is the whole per-server state; the others are what the UI shows (CompletionPopup,
 * DiagnosticList, LspInfoPopup) or caches on a buffer (LspSymbol, LspInlayHint).
 * Split out of data.h, which includes it.
 */

#include "base/define.h"
#include "os/os.h"
#include "base/jsonrpc_stream.h"

typedef struct lsp_client_t LspClient;

typedef enum
{
    LSP_NOT_STARTED = 0,
    LSP_INITIALIZING,
    LSP_READY,
    LSP_SHUTTING_DOWN,
    LSP_SHUTDOWN,
} LspState;

typedef struct
{
    int id;
    void (*callback)(struct lsp_client_t* lsp, const char* json);
} LspPending;

// What a semantic token is drawn as (lsp_highlight.c). NONE is for what the
// syntax highlighter already does well (strings, numbers, operators) and for
// kinds the editor has no colour for.
typedef enum
{
    LSP_TOKEN_NONE = 0,
    LSP_TOKEN_FUNCTION,
    LSP_TOKEN_PARAMETER,
    LSP_TOKEN_PROPERTY,
    LSP_TOKEN_CONSTANT,
    LSP_TOKEN_TYPE,
    LSP_TOKEN_DEFAULT,
    LSP_TOKEN_KEYWORD,
    LSP_TOKEN_COMMENT,
} LspTokenRole;

#define LSP_TOKEN_TYPES_MAX 64

// What a server said it can do for document highlights and semantic tokens
// (its initialize answer).
typedef struct
{
    int document_highlight;
    int tokens_full;
    int tokens_range;
    // The legend's token types, each as the role it is drawn in.
    unsigned char token_roles[LSP_TOKEN_TYPES_MAX];
    int token_type_count;
    // The bit of "deprecated" in a token's modifiers, 0 when the legend has none.
    unsigned int deprecated_mask;
} LspHighlightCaps;

// One (extension -> server) mapping registered via the Lisp `lsp-server`
// builtin, e.g. (lsp-server "py" "python" "pyright-langserver" "--stdio").
#define LSP_SERVER_MAX_ARGS 8
struct lspServerConfig_t
{
    char extension[16];
    char language_id[32];
    char* argv[LSP_SERVER_MAX_ARGS + 1]; // NULL-terminated, for os_proc_spawn()
};

struct lsp_client_t
{
    // ── Process ───────────────────────────────────────────────────────────────
    // The server, talking JSON-RPC over its stdin/stdout. NULL when none
    // is running.
    OsProc *proc;
    JsonRpcStream recv; // what it sent that isn't a whole message yet
    int completion_just_arrived;
    int completion_requested;
    char language_id[32]; // set from the matching lspServerConfig_t at start
    // The server's argv[0] (e.g. "clangd", "digestif"): what identifies
    // this client — a file belongs to the client whose command its own
    // lsp-server entry names (lspClientForBuffer() in buffer_lsp.c).
    char command[OS_PATH_MAX]; // path-sized: servers set by absolute path

    // ── State ─────────────────────────────────────────────────────────────────
    LspState state;
    int next_id;
    // What the server answered `initialize` with when it refused to start
    // (e.g. typescript-language-server without a TypeScript it accepts),
    // "" otherwise. Reported again, and the server retried, at the next
    // file of its language (bufferMaybeStartLsp()).
    char start_error[256];
    // How long what's queued for its stdin has sat there without the
    // server taking any of it (lspFlushWrites()), in ms of the editor
    // running: time asleep doesn't count.
    long long write_stall_ms;

    // ── Pending requests ──────────────────────────────────────────────────────
    LspPending pending[LSP_MAX_PENDING];
    int pending_count;

    // ── Completion context ────────────────────────────────────────────────────
    int completion_cursor_x; // screen position when
    int completion_cursor_y; // completion was requested

    // ── Completion debounce / staleness ───────────────────────────────────────
    int completion_debounce_pending;       // 1 = a request is scheduled but not sent yet
    long completion_debounce_deadline_ms;  // monotonic ms timestamp to fire at
    int completion_latest_request_id;      // id of the most recently *sent* completion
                                            // request; responses for older ids are stale

    // ── Document sync debounce ────────────────────────────────────────────────
    // Separate from the completion debounce above: fires a plain didChange
    // (no completion request) whenever the active buffer's `dirty` counter
    // has moved past what was last sent, regardless of which edit caused
    // it — see lspSyncDebounceTick() in lsp_client.c.
    int sync_debounce_pending;       // 1 = a resync is scheduled but not sent yet
    int inlay_hints;                 // 1 = the server answers textDocument/inlayHint
    long sync_debounce_deadline_ms;  // monotonic ms timestamp to fire at
    int sync_debounce_buffer_id;     // which buffer the pending resync is for

    // ── Completion trigger characters ─────────────────────────────────────────
    // Populated from the server's own initialize response. Falls back to
    // "." alone if the server didn't advertise any — without this,
    // punctuation-triggered completion (the dominant trigger in most
    // languages: "obj." in Python, "->"/"::" in C++) never fires; only
    // typing a following word-char keystroke did.
    char trigger_chars[LSP_MAX_TRIGGER_CHARS][LSP_TRIGGER_CHAR_MAXLEN];
    int num_trigger_chars;

    // ── Document sync ─────────────────────────────────────────────────────────
    // From the initialize response: whether the server takes incremental
    // didChange (textDocumentSync.change == 2), and whether it agreed to
    // UTF-8 positions (positionEncoding "utf-8") or uses the default,
    // UTF-16 code units. See lspDidChange().
    int sync_incremental;
    int utf8_positions;
    // Document highlights and semantic tokens (lsp_highlight.c).
    LspHighlightCaps hl;
};

typedef struct
{
    char label[128]; // display text  e.g. "printf"
    char insertText[512]; // textEdit.newText when the server sent one (a snippet's source, when `snippet`)
    int snippet;          // insertTextFormat 2: insertText is snippet syntax ($1, ${2:name}), see snippet.h
    char detail[64]; // type/sig hint e.g. "int (const char *, ...)"
    int kind; // LSP CompletionItemKind (1=Text,2=Method,3=Function…)
    // The range the server wants insertText to replace (textEdit.range, or
    // InsertReplaceEdit.replace) — the already-typed prefix, usually.
    // has_edit = 0 when the item carried no textEdit: accepting it then
    // replaces the word before the cursor instead.
    int has_edit;
    int edit_line;
    int edit_start_col;
    int edit_end_col;
} CompletionItem;

typedef struct
{
    CompletionItem items[COMPLETION_MAX_ITEMS];
    int count;
    int selected; // currently highlighted row
    int visible; // is the popup shown?
    int words_only; // no item is the server's (word_completion.c)
    int origin_x; // screen col where popup appears
    int origin_y; // screen row where popup appears
    char typed[64]; // the word typed so far, highlighted in the labels
} CompletionPopup;

// One semantic token, positioned in characters of its row.
typedef struct
{
    int line;
    int col;
    int len;
    unsigned char role; // LspTokenRole
    unsigned char strike;
    // The row's size and the hash of the token's text when it was answered:
    // what lets it be drawn, once the text has moved, only where it still is.
    int row_size;
    unsigned int hash;
} LspToken;

// One use of the symbol under the cursor (textDocument/documentHighlight),
// on one row.
typedef struct
{
    int line;
    int col;
    int len;
    int write; // an assignment, not a read
} LspMark;

// The highlights a buffer has (lsp_highlight.c).
typedef struct
{
    LspToken *tokens; // sorted by (line, col)
    int tokens_count;
    int tokens_numrows;  // rows the buffer had when they were answered
    int tokens_seq;      // edit_seq + 1 they were asked at; 0 = none, or a refresh wants new ones
    int tokens_first;    // the rows [first, last) a range answer covers
    int tokens_last;
    int tokens_ranged;
    int tokens_error_seq; // edit_seq + 1 an error ended the request at
    long long tokens_retry_at; // monotonic ms
    LspMark *marks; // sorted by (line, col)
    int marks_count;
    int marks_seq; // edit_seq + 1 they are for
    int rest_buffer; // the cursor, and since when it hasn't moved
    int rest_x;
    int rest_y;
    long long rest_since;
    int asked_x; // where the marks were last asked for; asked_seq 0 = nowhere
    int asked_y;
    int asked_seq;
    long long marks_retry_at;
} LspHighlightState;

// One symbol of a document (textDocument/documentSymbol) or of the whole
// project (workspace/symbol).
typedef struct {
  char *name;   // galloc'd
  char *detail; // galloc'd or NULL: the signature (document) or the
                // enclosing scope (workspace)
  char *path;   // galloc'd absolute path, workspace symbols only, else NULL
  int kind;     // LSP SymbolKind, see lspSymbolKindName()
  int depth;    // nesting: 0 at top level, 1 for a struct's fields, ...
  int line;     // 0-based, where the name is
  int col;
  int start_line; // 0-based, the whole symbol (doc comment to closing brace)
  int end_line;
} LspSymbol;

// One inlay hint (textDocument/inlayHint): text the server wants shown
// between the characters of a row without being part of it — a parameter
// name before an argument ("count:"), a deduced type.
typedef struct {
  int line;    // 0-based
  int col;     // the character it is drawn before
  char *label; // galloc'd, padding spaces included
} LspInlayHint;

// Numbered to match LSP's own DiagnosticSeverity (1=Error..4=Hint) exactly,
// so a server's raw severity int can be stored directly with no translation
// step — a mismatch here previously made severity-4 (Hint) diagnostics
// render as invisible blanks in the gutter (fell through to the "no
// diagnostic" case since nothing in the enum matched the value 4).
typedef enum { DIAG_ERROR = 1, DIAG_WARNING, DIAG_INFO, DIAG_HINT } DiagSeverity;

typedef struct
{
    int buffer_id;
    int line; // 0-based
    int col_start; // 0-based
    int col_end;
    DiagSeverity severity;
    char message[256];
} Diagnostic;

typedef struct
{
    Diagnostic entries[DIAG_MAX];
    int count;
} DiagnosticList;

/**
 * @brief Floating text box for LSP hover and signature help.
 * @details Lines are stored already cleaned up (markdown fences and
 * backticks stripped). hl_* marks a byte range of one line drawn in the
 * accent color — the active parameter of a signature.
 */
typedef enum { LSP_INFO_HOVER, LSP_INFO_SIGNATURE } LspInfoKind;

typedef struct
{
    char lines[LSP_INFO_MAX_LINES][LSP_INFO_LINE_W];
    int count;
    int visible;
    LspInfoKind kind;
    int anchor_x; // screen col of the cursor when it was requested
    int anchor_y; // screen row of the cursor when it was requested
    int hl_line;  // -1 when nothing is highlighted
    int hl_start;
    int hl_end;
} LspInfoPopup;

#endif // NARVAL_LSP_TYPES_H_
