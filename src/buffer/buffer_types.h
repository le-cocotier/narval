#ifndef NARVAL_BUFFER_TYPES_H_
#define NARVAL_BUFFER_TYPES_H_

/**
 * @file buffer_types.h
 * @brief A buffer: its rows, cursor, undo history, git info, LSP caches and terminal state.
 * @details The central record of the editor. It holds a terminal buffer's parser state and the LSP symbols cached
 * for the buffer, hence the includes.
 * Split out of data.h, which includes it.
 */

#include <stddef.h>
#include <time.h>
#include "os/os.h"
#include "lisp/lisp.h"
#include "base/text_types.h"
#include "term/term_types.h"
#include "lsp/lsp_types.h"

enum bufferStatus_e
{
    IDLE,
    READ_ONLY,
    READ_AND_WRITE,
};

// EXPLORER_BUFF: a read-only buffer whose rows are set programmatically
// from Lisp (editor-scratch-set-lines), not loaded from or saved to a
// real file — used for the file-explorer sidebar and for one-shot
// generated content like a project tree dump.
enum buffer_type { FILE_BUFF, TERMINAL_BUFF, EXPLORER_BUFF };

// ── Undo/redo ────────────────────────────────────────────────────────────
//
// Each entry records one atomic, self-inverting row-level edit. Direction
// (undo vs redo) is decided by which function is replaying the entry, not
// by the entry itself — see bufferUndo()/bufferRedo() in buffer_undo.c:
//   INSERT_CHAR (row,col,ch): undo deletes ch at (row,col); redo re-inserts it.
//   DELETE_CHAR (row,col,ch): undo re-inserts ch at (row,col); redo deletes it.
//   SPLIT_LINE  (row,col):    undo joins row+1 back into row at col;
//                             redo splits row at col again.
//   JOIN_LINE   (row,col):    undo splits row at col (recreating row+1);
//                             redo joins row+1 back into row.
//   INSERT_ROW  (row):        undo removes the (blank) row at `row`;
//                             redo re-inserts a blank row there.
//   INSERT_TEXT (row,col,text): undo deletes `text` starting at (row,col);
//                             redo inserts it again.
//   DELETE_TEXT (row,col,text): undo inserts `text` at (row,col); redo
//                             deletes it again.
// The two TEXT kinds cover bulk edits (paste, region delete, LSP edits) in
// one entry each, however long the text; it is a galloc'd UTF-8 string
// ('\n' between lines) owned by the entry.
// Consecutive entries sharing a group_id are undone/redone together in one
// user-facing call — see undoRecord()'s contiguity check for how a group
// is extended vs. broken.
typedef enum
{
    UNDO_INSERT_CHAR,
    UNDO_DELETE_CHAR,
    UNDO_SPLIT_LINE,
    UNDO_JOIN_LINE,
    UNDO_INSERT_ROW,
    UNDO_INSERT_TEXT,
    UNDO_DELETE_TEXT,
} UndoKind;

typedef struct
{
    UndoKind kind;
    int row, col;
    Utf8Char ch; // meaningful for INSERT_CHAR / DELETE_CHAR only
    char* text;  // meaningful for INSERT_TEXT / DELETE_TEXT only
    int group_id;
} UndoEntry;

typedef struct
{
    UndoEntry* entries;
    int count;
    int capacity;
} UndoList;

// One line's git working-tree status, cached on the buffer — see
// bufferRefreshGitInfo() in buffer_git.c.
// DELETED_BELOW: lines were deleted right after this one; DELETED_ABOVE:
// before it (a deletion at the top of the file has no line before it).
typedef enum {
    GIT_LINE_NONE = 0,
    GIT_LINE_ADDED,
    GIT_LINE_MODIFIED,
    GIT_LINE_DELETED_BELOW,
    GIT_LINE_DELETED_ABOVE
} GitLineStatus;

// A collapsed fold: the rows start + 1 .. end are hidden, row `start` (the
// header) stays on screen — see fold.h.
typedef struct
{
    int start, end;
} FoldRange;

typedef struct buffer_t
{
    enum buffer_type type;
    int buffer_id;
    int b_lsp_open;
    int x, y; /**< Position in the file */
    // The pane (EditorPane.id) whose cursor x/y is, and where it was when
    // that pane last lost focus: x/y moved since means something put the
    // cursor somewhere on purpose (a jump), which the next pane keeps.
    int cursor_pane;
    int cursor_left_x, cursor_left_y;
    // Daemon mode: windows waiting in a prompt with this buffer active,
    // while other windows are served. It can't be killed meanwhile.
    int prompt_holds;
    Row* row;
    int numrows;
    int b_has_changed;
    Utf8Char* filename;
    // Highlight as this extension's language instead of the filename's
    // ("" = by filename). Set with buffer-set-syntax, for generated buffers
    // like a diff view.
    char syntax[16];
    Utf8Char* path;
    Utf8Char* fullname;

    OsPty *pty;                   // the shell, for a terminal buffer; NULL otherwise
    TermParserState term_state;

    enum bufferStatus_e state;
    int dirty; /**< Has this buffer been modified since last save */
    // The file was loaded with CRLF line endings: the rows hold the lines
    // without their '\r', and editorSave() writes "\r\n" back. New files
    // and LF files are written with "\n" (on Windows too).
    int crlf;
    // The file holds NUL bytes (so it isn't only text) and doesn't end with
    // a newline: saving doesn't add one.
    int no_final_newline;
    // Counts every edit, like `dirty`, but is never reset: saving clears
    // `dirty`, and an edit + save inside the sync debounce used to look
    // "already synced" while the version number sent to the server went
    // back to 1. LSP document versions are derived from it (see
    // lspDocumentVersion() in lsp_sync.c), so they only ever go up.
    int edit_seq;
    // Value of `edit_seq` as of the last didChange (or didOpen) sent for
    // this buffer. lspSyncDebounceTick() compares the two to notice ANY
    // edit — typing, deleting, undo/redo, paste, kill-region, LSP-applied
    // edits — not just the word-char/trigger-char keystrokes that arm
    // completion.
    int lsp_synced_seq;
    // The text as the server last saw it (didOpen or didChange), so the
    // next didChange can send only the range that changed. NULL until the
    // buffer is opened on a server that syncs incrementally.
    char *lsp_sent_text;
    size_t lsp_sent_len;

    // ── Undo/redo (per-buffer; zero-initialized by bufferCreate's calloc) ──
    UndoList undo_stack;
    UndoList redo_stack;
    int undo_next_group_id;
    // While set (bufferUndoGroupBegin/End), every recorded edit joins the
    // current group, so a multi-edit command undoes in one step.
    int undo_group_hold;
    int undo_group_open;    // can the tail of undo_stack still be extended?
    UndoKind undo_last_kind;
    int undo_last_row, undo_last_col;

    // ── Selection (mark & region) ───────────────────────────────────────
    int mark_active;
    int mark_x, mark_y;

    // ── Git integration (modeline branch + per-line diff gutter) ────────
    // Refreshed on buffer-open and after-save (see bufferRefreshGitInfo()),
    // not every frame — shelling out to git on every ~50ms redraw tick
    // would be far too slow.
    int git_available;         // 1 once a branch name has been resolved
    char git_branch[64];
    int git_dirty;             // `git status --porcelain` non-empty for this file
    GitLineStatus* git_lines;  // one entry per row, NULL until refreshed
    int git_lines_count;       // rows git_lines[] currently covers

    // ── LSP decorations ──────────────────────────────────────────────────
    // The server's symbols (sticky scroll, breadcrumbs) and inlay hints for
    // this buffer, asked for in the background once the server has caught
    // up with an edit (lspDecorationsTick()). Between an edit and the
    // answer, rows may have moved: they're drawn as they are, a moment
    // stale, rather than blinking off.
    LspSymbol* lsp_symbols;
    int lsp_symbols_count;
    // Which of them have a body (functions, structs, ...: what sticky scroll
    // and breadcrumbs look for), by index, and whether those come sorted by
    // start line: every frame looks them up, and a big header has tens of
    // thousands of symbols but few scopes. See lspUiIndexScopes().
    int* lsp_scopes;
    int lsp_scopes_count;
    int lsp_scopes_sorted;
    LspInlayHint* lsp_hints; // sorted by (line, col)
    int lsp_hints_count;
    // Hints are asked for around what the panes show, not the whole file
    // (a big file's are megabytes): the rows [first, last) they cover, and
    // the edit_seq + 1 they were asked for at.
    int lsp_hints_first, lsp_hints_last;
    int lsp_hints_seq;
    int lsp_decor_seq; // edit_seq + 1 the symbols were asked for at; 0 = never
    // Struct layout notes (lspToggleStructLayout()), one per line, drawn
    // after it while lsp_layout_seq is still edit_seq + 1.
    LspInlayHint* lsp_layout;
    int lsp_layout_count;
    int lsp_layout_seq;
    // The other uses of the word under the cursor, and the server's semantic
    // tokens (lsp_highlight.c).
    LspHighlightState lsp_hl;

    // ── Syntax highlighter: block-comment state cache ────────────────────
    // highlight_line() only ever sees whichever rows are currently on
    // screen — it has no way to know, from a mid-file scroll position,
    // whether row Y starts inside an unclosed "/* ... */" that opened
    // somewhere above the visible window. comment_state[Y] answers that:
    // 1 if row Y starts inside such a comment. Only a prefix is ever kept
    // valid: an edit to row N truncates it to rows [0, N], and a read of
    // row Y extends it just far enough to cover Y — so typing in a big
    // file never rescans more than the rows between the edit and the top
    // of the screen. See ensureCommentState() in syntax_highlighter.c.
    unsigned char* comment_state;
    int comment_state_cap;       // slots allocated in comment_state[]
    int comment_state_known;     // rows [0, known) hold a valid entry
    int comment_state_rows_seen; // numrows as of the last tracked change

    // ── Folds (fold.c) ───────────────────────────────────────────────────
    // The collapsed ones, sorted by start (a fold inside another one stays
    // collapsed while the outer one is open: it follows the outer one). Kept
    // in step with the rows by foldLinesShifted().
    FoldRange *folds;
    int fold_count;
    int fold_cap;

    // Which key prefix to activate when this buffer gets focus, for
    // buffers that come with their own keymap. Only meaningful for
    // EXPLORER_BUFF, which used to imply "explorer" and nothing else —
    // now the explorer sidebar and the search results buffer are the
    // same kind of read-only scratch buffer wanting two different
    // keymaps, so the name lives on the buffer instead of being
    // hardcoded by type. Empty means "explorer", which is what every
    // scratch buffer got before this existed.
    char focus_prefix[64];

    // Autosave (autosave.c): `dirty` as of the last copy written, and when
    // it was written.
    int autosaved_dirty;
    time_t autosave_time;

    // The file as last read or written (file_io.c, fileChangedOnDisk()):
    // disk_known is 0 for a file that didn't exist yet. disk_conflict: it
    // changed on disk and the user kept their version, so saving asks.
    int disk_known;
    long long disk_mtime;
    long long disk_size;
    int disk_conflict;

    // buffer-local-set / buffer-local (builtins_edit.c): an alist of
    // (symbol . value). lisp_null() — all zero — when empty.
    Lisp locals;
    // The buffer's project: index + 1 into E.projects, 0 while not looked
    // up yet, -1 for none. Resolved once, by projectActivateForBuffer().
    int project;

    struct buffer_t* next;
    struct buffer_t* prev;

} Buffer;

#endif // NARVAL_BUFFER_TYPES_H_
