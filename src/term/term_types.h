#ifndef NARVAL_TERM_TYPES_H_
#define NARVAL_TERM_TYPES_H_

/**
 * @file term_types.h
 * @brief The state of the terminal emulator for one pty: TermParseState and TermParserState, and the TermScreen it draws on.
 * @details Used by Buffer (a terminal buffer carries its parser state) and by ansi_parser.c.
 * Split out of data.h, which includes it.
 */

#include "base/define.h"
#include "base/text_types.h"

typedef enum
{
    TPARSE_GROUND,
    TPARSE_ESC,
    TPARSE_CSI,
    TPARSE_OSC,       // consuming/discarding an OSC string
    TPARSE_OSC_ESC,   // saw ESC while inside OSC — might be the ST terminator (ESC \)
    TPARSE_ESC_INTER, // ESC + intermediate byte (ESC ( B, ESC # 8, ...): one more byte ends it
} TermParseState;

/**
 * @brief Live parser state for one PTY's output stream — cursor position,
 * current SGR attribute, and CSI-sequence-in-progress buffer.
 */
typedef struct term_parser_state_t
{
    TermParseState state;
    int params[CSI_MAX_PARAMS];
    int nparams;
    int csi_private;                  // CSI's '?', '>', '<' or '=' prefix byte, or 0
    int csi_intermediate;             // CSI had an intermediate byte (CSI ! p, CSI SP q, ...)
    int cursor_x;                     // screen column (wide characters take two)
    int cursor_y;                     // row index in the buffer
    int saved_cursor_x, saved_cursor_y;
    TermCellAttr saved_attr;
    int screen_top_row;
    int pane_height;
    // The pane's width, for wrapping (0: not known, lines don't wrap), and
    // xterm's pending wrap: a character went in the last column, and the
    // cursor stays there until the next one goes to the next line.
    int pane_width;
    int wrap_pending;
    // Scroll region (DECSTBM): its first screen row counted from 0, its
    // last counted from 1, 0 meaning the screen's last row whatever the
    // pane's height (so a zeroed state has no region).
    int scroll_top, scroll_bottom;
    // Alternate screen (CSI ? 1049 h, used by vim, less, htop): the normal
    // screen's rows wait here, and buf->row holds the alternate screen.
    int alt_screen;
    Row* main_rows;
    int main_numrows;
    int main_top_row;
    // Scrollback kept above the screen, in rows: older ones are dropped
    // (0: no limit). rows_dropped counts every row dropped so far, for
    // whoever keeps row numbers into this buffer (a pane's scroll).
    int scrollback_max;
    long rows_dropped;
    // The project the terminal was opened in, as an index into E.projects
    // plus 1 (0: none): its TERMINAL-SCROLLBACK is the one that applies.
    int owner_project;
    // Where the last character went: the cursor's column, on row
    // col_cache_y, starts at character col_cache_idx (see putChar()).
    int col_cache_valid;
    int col_cache_y, col_cache_x, col_cache_idx;

    TermCellAttr current_attr;
    // CSI ? 25 l: the program hid the cursor (the GUI window doesn't draw it).
    int cursor_hidden;

    // Multi-byte UTF-8 reassembly across possibly-fragmented read() calls
    unsigned char utf8_pending[4];
    int utf8_pending_len;
    int utf8_expected_len;
} TermParserState;

/**
 * @brief The screen the terminal emulator (ansi_parser.c) draws on: the
 * rows, how many there are, the parser's state, and what the owner needs to
 * know when they change. Not a copy: every field points into the owner's
 * memory (a terminal Buffer's rows, a window's grid), so the owner sees each
 * change at once. A Buffer lends one with bufferTermScreen().
 */
typedef struct term_screen_t
{
    Row** rows;               // the array of rows (it moves when it grows)
    int* numrows;             // how many rows there are
    TermParserState* state;
    // Row numbers the owner keeps into the rows (a cursor, a mark), moved up
    // when scrollback is dropped. NULL: it keeps none.
    int* y;
    int* mark_y;
    // Called after a row went in at `at`, with `owner`. NULL: nothing to tell.
    void (*row_inserted)(void* owner, int at);
    void* owner;
} TermScreen;

#endif // NARVAL_TERM_TYPES_H_
