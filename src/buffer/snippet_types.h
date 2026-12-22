#ifndef NARVAL_SNIPPET_TYPES_H_
#define NARVAL_SNIPPET_TYPES_H_

/**
 * @file snippet_types.h
 * @brief A snippet being filled in: the tab stops still to visit.
 * @details Split out of data.h, which includes it (E.snippet). See snippet.h.
 */

// A position in a buffer: row, and column in characters.
typedef struct {
  int row;
  int col;
} SnippetPos;

// One tab stop of a live snippet: the range its placeholder text covers
// (empty for a bare $1), kept up to date while the text around it changes.
typedef struct {
  SnippetPos start;
  SnippetPos end;
} SnippetRange;

// The snippet the user is tabbing through, in one buffer. Not active (0)
// when none is, or once its last stop was reached.
typedef struct {
  int active;
  int buffer_id;
  SnippetRange *stops; // in tab order; the last is where the cursor ends up ($0)
  int count;
  int current;     // index into stops: where the cursor was last put
  int undo_count;  // the buffer's undo_stack.count after the last edit seen: a
                   // different one means an undo/redo this module can't follow
} SnippetSession;

#endif // NARVAL_SNIPPET_TYPES_H_
