#ifndef NARVAL_JUMPLIST_H_
#define NARVAL_JUMPLIST_H_

/**
 * @file jumplist.h
 * @brief The jump list: CTRL-o goes back to where a jump started, ALT-o forward again.
 * @details Every LSP jump (go to definition, a reference, a workspace symbol, a diagnostic) first records the
 * cursor's position, file buffers only. Entries are {path, line, col}; the list keeps the last 100. Recording a
 * place that is already in the list (same path and line) moves it to the end rather than adding a second one,
 * and recording while in the middle of the list (after going back) drops the entries ahead.
 *
 * Going back from the tip first records where the cursor is, so that going forward can return to it.
 * The list is per window (E.jumps, swapped by the daemon).
 */

#include "project/project_types.h"

#define JUMP_LIST_MAX 100

// ─── The list itself (pure: no editor state) ───────────────────────────────

// Releases the entries and empties the list.
void jumpListFree(JumpList *list);

/**
 * @brief Records a place the cursor is about to leave.
 */
void jumpListPush(JumpList *list, const char *path, int line, int col);

/**
 * @brief The place before the one we are at, `path`:`line`:`col` being where the cursor is now (recorded
 * when we are at the tip, so that jumpListForward() can come back to it).
 * @param out Set to the entry; its path belongs to the list and is valid until the next call that changes it.
 * @return 1, or 0 when there is nothing behind.
 */
int jumpListBack(JumpList *list, const char *path, int line, int col, JumpEntry *out);

/**
 * @brief The place after the one we are at. @return 1, or 0 when already at the tip.
 */
int jumpListForward(JumpList *list, JumpEntry *out);

// ─── On the editor ─────────────────────────────────────────────────────────

// Records the active pane's cursor, when it is in a file buffer. Called before every LSP jump.
void jumpPush(void);

// Opens `path` (if needed), shows it and puts the cursor at 0-based line/col, clamped to the text.
// Doesn't record anything. @return 1 if it got there.
int jumpGoto(const char *path, int line, int col);

// The commands behind (jump-back) and (jump-forward). Tell the user when there is nowhere to go.
void jumpBack(void);
void jumpForward(void);

#endif // NARVAL_JUMPLIST_H_
