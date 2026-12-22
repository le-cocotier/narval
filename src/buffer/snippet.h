#ifndef NARVAL_SNIPPET_H_
#define NARVAL_SNIPPET_H_

/**
 * @file snippet.h
 * @brief Snippets: text with tab stops, as LSP completions and (snippet-insert ...) give it.
 * @details Parsing follows the LSP / TextMate grammar: `$1`, `${1}`, `${1:placeholder}` (placeholders may
 * nest), `${1|one,two|}` (the first choice is inserted), `$0` (where the cursor ends up), `$TM_FILENAME`-style
 * variables, and `\$ \} \\` as escapes. A second `$1` is a mirror: it gets the first one's placeholder text once,
 * but is not kept in sync while the first is edited. Not supported: variable and placeholder transforms
 * (`${1/re/fmt/}` just becomes an empty stop).
 *
 * Inserting one starts a session (E.snippet): TAB goes to the next stop, SHIFT-TAB to the previous one, a
 * placeholder is selected and typing over it replaces it, and the last stop ends the session. The stops follow
 * the text as it is edited (snippetNoteEdit(), called by the undo recorder), and the session also ends when the
 * cursor leaves the current stop or an undo/redo happens.
 */

#include "buffer/buffer_types.h"
#include "buffer/snippet_types.h"

// One tab stop, in characters from the start of the expanded text.
typedef struct {
  int number; // 1.. for the stops the user visits; 0 for the final cursor position
  int start;
  int end;
} SnippetStop;

typedef struct {
  char *text;         // galloc'd, what gets inserted (newlines indented)
  int length;         // characters in text
  SnippetStop *stops; // galloc'd, in tab order, ending with the $0 stop (implicit at the end of text if absent)
  int count;
} Snippet;

// What `$TM_FILENAME` and friends expand to; any may be NULL.
typedef struct {
  const char *filename;  // "main.c"
  const char *filepath;  // "/home/me/src/main.c"
  const char *directory; // "/home/me/src"
} SnippetVars;

/**
 * @brief Parses snippet source into the text to insert and its tab stops.
 * @param indent Added after every newline of the snippet (the indentation of the line it's inserted on); may be NULL.
 * @param vars For the `$TM_*` variables; may be NULL.
 * @return 1 on success (free with snippetFree), 0 when the source is nested too deeply.
 */
int snippetParse(const char *src, const char *indent, const SnippetVars *vars, Snippet *out);
void snippetFree(Snippet *snippet);

/**
 * @brief Replaces [start_row:start_col, end_row:end_col) of `buf` with the expansion of snippet source `src`,
 * indented like the line it starts on, and starts tabbing through its stops: the cursor goes to the first one.
 * A snippet without any stop leaves the cursor after the text. Undone in one step.
 * @return 1 if inserted, 0 when the buffer can't be edited (read-only, a terminal) or `src` is unusable.
 */
int snippetInsert(struct buffer_t *buf, int start_row, int start_col, int end_row, int end_col, const char *src);

/**
 * @brief TAB / SHIFT-TAB while a snippet is being filled in: moves to its next / previous stop.
 * @param key keyToString() of the key.
 * @return 1 if the key was used; 0 when no snippet is active, or the cursor is no longer in its current stop
 * (the session is then over, and the key does what it normally does).
 */
int snippetHandleKey(struct buffer_t *buf, const char *key);
// 1 and the selected placeholder deleted, if the cursor is on a selected placeholder of the active snippet. Typing
// or BACKSPACE over a placeholder calls it first.
int snippetReplaceSelection(struct buffer_t *buf);
// Next / previous stop (the commands behind the keys). @return 1 if it moved.
int snippetNext(struct buffer_t *buf);
int snippetPrev(struct buffer_t *buf);
// Forgets the active snippet (the cursor stays where it is).
void snippetEnd(void);
// Is a snippet being filled in, in `buf`?
int snippetActive(const struct buffer_t *buf);

/**
 * @brief Keeps the stops where the text moves them: called by the undo recorder for every edit made by typing,
 * deleting or applying a text edit (not for undo/redo).
 * @param text The inserted or deleted text, for UNDO_INSERT_TEXT / UNDO_DELETE_TEXT.
 */
void snippetNoteEdit(struct buffer_t *buf, UndoKind kind, int row, int col, const char *text);

// Releases a saved session's stops (the daemon swaps one per window).
void snippetFreeSession(SnippetSession *session);

#endif // NARVAL_SNIPPET_H_
