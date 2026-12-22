#ifndef NARVAL_CONFIG_TYPES_H_
#define NARVAL_CONFIG_TYPES_H_

/**
 * @file config_types.h
 * @brief What the Lisp configuration fills in: Theme, struct const_t (the settings), prefixes, key bindings and hooks.
 * @details Holds Lisp values (key commands, hook callbacks), so it includes lisp.h.
 * Split out of data.h, which includes it.
 */

#include "lisp/lisp.h"

typedef struct theme
{
    char* BACKGROUND_COLOR;
    char* LINE_CURSOR_BACKGROUND;
    char* COLOR_KEYWORD;
    char* COLOR_TYPE;
    char* COLOR_STRING;
    char* COLOR_COMMENT;
    char* COLOR_NUMBER;
    char* COLOR_DEFAULT;
    char* COLOR_ADDED;   // diff "+" lines
    char* COLOR_REMOVED; // diff "-" lines
    char* DEBUG_LINE_BACKGROUND; // the line the debugger stopped on
    // Status bar: the bar itself, and the highlighted block for the
    // active buffer on its left (see editorDrawStatusBar() in status_bar.c).
    char* STATUS_BAR_FG;
    char* STATUS_BAR_BG;
    char* STATUS_ACCENT_FG;
    char* STATUS_ACCENT_BG;
    // What a language server's semantic tokens colour (see lsp_highlight.c):
    // the names the syntax highlighter can't tell apart. Types, keywords,
    // strings, numbers and comments reuse the roles above.
    char* COLOR_FUNCTION;
    char* COLOR_PARAMETER;
    char* COLOR_PROPERTY;
    char* COLOR_CONSTANT; // macros and enumerators
    // Behind the other uses of the symbol under the cursor: read, and
    // written (an assignment).
    char* HIGHLIGHT_BACKGROUND;
    char* HIGHLIGHT_WRITE_BACKGROUND;
} Theme;

// Theme is nothing but these char* fields, freed in a loop (deInitEditor).
#define THEME_COLOR_COUNT ((int)(sizeof(Theme) / sizeof(char *)))

struct const_t
{
    int TAB_LENGTH;
    int QUIT_TIMES;
    int LSP;
    int LINE_NUMBERS;  // (define LINE-NUMBERS #t) — draw the line-number gutter
    int WHICH_KEY;     // (define WHICH-KEY #t)    — pending-prefix / M-x help panel
    int WORD_COMPLETION;    // (define WORD-COMPLETION #t) — complete from the words of the open files and the project
    int LSP_SIGNATURE_HELP; // (define LSP-SIGNATURE-HELP #t) — signature popup on "(" and ","
    int LSP_SNIPPETS;       // (define LSP-SNIPPETS #t) — tell servers snippets are understood: completions get tab stops
    int AUTOSAVE_INTERVAL; // (define AUTOSAVE-INTERVAL 15) — seconds; 0 = off (autosave.c)
    int SESSION_RESTORE;   // (define SESSION-RESTORE #t) — reopen a project's files and panes (session.c)
    int STICKY_SCROLL;      // (define STICKY-SCROLL #t) — enclosing definitions pinned atop a pane
    int BREADCRUMBS;        // (define BREADCRUMBS #t) — "struct › function" in the status bar
    int INLINE_DIAGNOSTICS; // (define INLINE-DIAGNOSTICS #t) — the message after the line
    int INLAY_HINTS;        // (define INLAY-HINTS #t) — parameter names / types inside the line
    int DOCUMENT_HIGHLIGHT; // (define DOCUMENT-HIGHLIGHT #t) — the other uses of the symbol under the cursor
    int SEMANTIC_TOKENS;    // (define SEMANTIC-TOKENS #t) — names coloured by what the server says they are
    int DEBUG_INLINE_VALUES; // (define DEBUG-INLINE-VALUES #t) — variables' values after the lines, while paused
    int MOUSE;              // (define MOUSE #t) — wheel scrolling and click-to-place
    int MOUSE_REVERSE_SCROLL; // (define MOUSE-REVERSE-SCROLL #f) — the wheel scrolls the other way
    int EXTENDED_KEYS;      // (define EXTENDED-KEYS #t) — ask for modifyOtherKeys (Ctrl+1, Ctrl+.)
    int GUI_FONT_SIZE;      // (define GUI-FONT-SIZE 14) — narval-gui's font size, points
    int TERMINAL_SCROLLBACK; // (define TERMINAL-SCROLLBACK 10000) — rows a terminal pane keeps; 0 = all
};

struct prefix_t
{
    char prefix_name[64];
    int prefix_id;
    // (add-prefix "name" #t) — a sticky prefix stays active across
    // keystrokes that don't themselves change it, instead of
    // executeKeyBind() auto-resetting to "no-prefix" after every command.
    // "user" (the CTRL-x <key> style, one-shot by design) and "term"
    // (nothing but ESCAPE is ever mapped under it, so the reset never
    // actually fires) don't need this; a prefix meant for continuous
    // navigation while it's active (e.g. arrow keys in a sidebar) does.
    int sticky;
};

struct keyBind_t
{
    char* key_sequence;
    int prefix_id;
    Lisp command;
    // NULL: global. Otherwise " ext1 ext2 " (space-delimited both ends):
    // the binding only applies in buffers with one of these extensions, and
    // there it wins over a global binding of the same key.
    char* extensions;
};

/**
 * @brief One (event-name, callback) registration made via the Lisp
 * `add-hook` builtin. Several bindings may share the same event_name —
 * runHooks() calls all of them, in registration order.
 */
struct hookBind_t
{
    char event_name[64];
    Lisp callback;
};

#endif // NARVAL_CONFIG_TYPES_H_
