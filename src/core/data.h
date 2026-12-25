#ifndef DATA_H_
#define DATA_H_

#include <signal.h> // sig_atomic_t (standard C)
#include <stdio.h>
#include <time.h>

#include "base/define.h"
#include "lisp/lisp.h"
#include "os/os.h"
#include "base/jsonrpc_stream.h"
#include "base/append_buffer.h"
#include "base/text_types.h"
#include "term/term_types.h"
#include "ui/layout_types.h"
#include "buffer/syntax_types.h"
#include "core/config_types.h"
#include "project/project_types.h"
#include "lsp/lsp_types.h"
#include "ui/popup_types.h"
#include "buffer/buffer_types.h"
#include "buffer/snippet_types.h"


/**
 * \struct EditorConfig
 * \brief Containing our editor state.
 */
typedef struct editor_config_t
{
    int cursor_x, cursor_y; /**< Cursor position */
    int screenrows; /**< Terminal height*/
    int screencols; /**< Terminal width*/

    ScreenLayout layout;

    // One client per language server (keyed by its command), created the
    // first time a file for it is opened — see bufferMaybeStartLsp() and
    // lspClientForBuffer() in buffer_lsp.c. Several run side by side.
    LspClient* lsp_clients[LSP_MAX_CLIENTS];
    int number_of_lsp_clients;
    CompletionPopup lsp_completion;
    DiagnosticList lsp_diagnostics;
    LspInfoPopup lsp_info;

    BufferSwitcherPopup buffer_switcher;
    ListPopup list_popup;
    FileFinder file_finder;

    struct lspServerConfig_t* lsp_servers;
    int number_of_lsp_servers;

    // One entry per extension registered via (syntax-define-language ...).
    LanguageSyntax* languages;
    int number_of_languages;

    int dirty;

    Utf8Char* status_msg;
    time_t status_msg_time;

    struct const_t constantes;
    int quit_times_buffer;

    // The working directory relative paths, the open-file prompt and new
    // terminal panes start from (editorGetCwd()). NULL: the process's. In
    // the daemon, the current window's (from its client).
    const char* cwd;
    // which-key (which_key.c): the prefix it last saw pending, and since
    // when (ms), so the panel shows only once a chord has settled.
    int which_key_prefix;
    long which_key_since;

    // ── Projects (project.c) ────────────────────────────────────────────
    // constantes is the current project's copy of the settings;
    // global_constantes is what init.lisp alone set, for projects
    // without a config of their own.
    struct const_t global_constantes;
    Project* projects;
    int number_of_projects;
    int current_project; // index into projects, -1 for none

    char* init_file_path;
    FILE* fd_init_file;
    LispContext ctx; /** Lisp context */
    Lisp ctx_data; /** Lisp data context */
    LispError ctx_error; /** Lisp ctx error */

    struct keyBind_t* key_binds;
    int number_of_keybinds;

    struct hookBind_t* hooks;
    int number_of_hooks;

    struct prefix_t* prefix;
    int number_of_prefix;
    int prefix_state;

    // ── which-key style help ────────────────────────────────────────────
    // prompt_input borrows editorPrompt()'s in-progress buffer while a
    // prompt is up (NULL otherwise) so the help panel can filter live on
    // what's been typed; prompt_is_command marks the M-x prompt
    // specifically, since that's the only one whose candidates are
    // commands rather than file paths or free text.
    Utf8Char* prompt_input;
    int prompt_is_command;
    // The M-x match ENTER runs, moved with the arrow keys (0: the best).
    int prompt_command_selected;
    // TAB completion's matches in a path prompt, shown in the help panel
    // while TAB is being pressed (borrowed from editorPrompt(), NULL
    // otherwise), and the one the prompt holds (-1: their common prefix).
    char** prompt_matches;
    int prompt_match_count;
    int prompt_match_selected;

    int exit_requested;
    // The process's exit status once it stops: 0, or 1 after (editor-abort)
    // so a program that waits on `narval -w` (git commit) sees the edit was
    // abandoned.
    int exit_status;

    // initialized: init.lisp has finished loading (set by initEditor()).
    // batch: no screen, messages go to stdout (narval --sync-packages).
    int initialized;
    int batch;
    // narval --no-config: started without reading init.lisp.
    int no_config;
    // Screen cell (0-based, row 0 = top line) of the last mouse report,
    // set by readUtf8Char() alongside the WHEEL-*/MOUSE-* key it returns.
    int mouse_row;
    int mouse_col;
    // The modifiers held at that report, KEY_MOD_SHIFT | KEY_MOD_ALT |
    // KEY_MOD_CTRL (what Shift+click extends the selection with).
    int mouse_mods;

    Buffer *buffers;
    int number_of_buffer;

    // Per window (daemon.c's ClientView): where jumps came from (jumplist.c),
    // and the snippet being tabbed through (snippet.c).
    JumpList jumps;
    SnippetSession snippet;

    Theme theme;

    volatile sig_atomic_t winch_pending; // set by SIGWINCH handler, processed in main loop
} EditorConfig;

#endif
