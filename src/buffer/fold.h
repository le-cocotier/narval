#ifndef NARVAL_FOLD_H_
#define NARVAL_FOLD_H_

/**
 * @file fold.h
 * @brief Code folding: collapsing the indented block under a line into that line.
 * @details A fold is found from the indentation, so it works in every language and without a language
 * server: a row is a header when the next non-blank row is indented deeper than it, and its block runs
 * to the last row before the indentation comes back to the header's. Blank rows, and `#` lines at column 0
 * (preprocessor directives, comments), never end a block. A closing line (`}`, `end`, `)`) sits at the
 * header's indentation, so it stays on screen under the folded header. A `{` on a line of its own goes
 * with the line above it.
 *
 * A collapsed fold hides the rows after its header. Folds are kept per buffer, so every pane showing the
 * buffer sees them. A fold inside another one stays collapsed when the outer one is opened.
 *
 * Everything that walks the rows on screen (drawing, scrolling, the cursor keys, the mouse) asks
 * foldNextVisible() and the other helpers here, so with no fold collapsed they all reduce to the old
 * `row + 1` arithmetic.
 */

#include "buffer/buffer_types.h"

#include <stddef.h>

// ─── Finding foldable blocks (pure: the rows only) ─────────────────────────

/**
 * @brief The block that `row` heads, or the innermost block it is in.
 * @param tab_width Columns a tab counts for in the indentation (TAB-LENGTH)
 * @param start Set to the header row
 * @param end Set to the last row of the block
 * @return 1 if there is one, 0 for a row outside any indented block
 */
int foldRangeAt(const struct buffer_t *buf, int row, int tab_width, int *start, int *end);

// ─── What is collapsed ────────────────────────────────────────────────────

// 1 if `row` is hidden inside a collapsed fold.
int foldIsHidden(const struct buffer_t *buf, int row);

// The last hidden row of the collapsed fold whose header is `row`, or -1 when `row` heads none.
int foldCollapsedEnd(const struct buffer_t *buf, int row);

// How many rows `row` hides (0: it is not a collapsed header).
int foldHiddenCount(const struct buffer_t *buf, int row);

// The first visible row after `row` (numrows when there is none).
int foldNextVisible(const struct buffer_t *buf, int row);

// The last visible row before `row` (-1 when there is none).
int foldPrevVisible(const struct buffer_t *buf, int row);

// The header of the fold hiding `row`; `row` itself when it is visible.
int foldVisibleHeader(const struct buffer_t *buf, int row);

// How many visible rows there are in [from, to).
int foldVisibleBetween(const struct buffer_t *buf, int from, int to);

// The visible row `n` visible rows after `row` (n < 0: before), stopping at the first/last row.
int foldVisibleOffset(const struct buffer_t *buf, int row, int n);

// The row after the last one a pane `height` rows high shows from `top` (top + height with no fold; it can be
// past the end of the buffer then).
int foldViewBottom(const struct buffer_t *buf, int top, int height);

// What a collapsed header shows after its text: "  ⋯ 12 lines". Writes it to `out` (NUL-terminated) and
// returns its length in bytes; its width on screen is that minus 2 (the ⋯ is three bytes, one column).
int foldMarkerText(int hidden, char *out, size_t size);

// ─── Changing it ──────────────────────────────────────────────────────────

// Collapses rows start + 1 .. end under `start`. @return 1 if that changed anything.
int foldCollapse(struct buffer_t *buf, int start, int end);

// Opens the collapsed fold whose header is `row`. @return 1 if there was one.
int foldExpand(struct buffer_t *buf, int row);

// Opens every fold that hides `row`. @return how many it opened (0: `row` was visible).
int foldReveal(struct buffer_t *buf, int row);

// Collapses every block of the buffer / opens every fold. @return how many folds there are afterwards.
int foldCollapseAll(struct buffer_t *buf, int tab_width);
void foldExpandAll(struct buffer_t *buf);

// Toggles the fold at `row`: a collapsed header opens, otherwise the block at `row` collapses.
// @return 1 if it collapsed, 0 if it opened, -1 when there was nothing to fold.
int foldToggle(struct buffer_t *buf, int row, int tab_width);

// Keeps the folds on their rows after `delta` rows were inserted at `at` (delta > 0), or the rows
// [at, at - delta) were removed (delta < 0). Called with the other row bookkeeping, e.g. the breakpoints.
void foldLinesShifted(struct buffer_t *buf, int at, int delta);

// Drops the folds that no longer fit the rows (a buffer reloaded shorter).
void foldValidate(struct buffer_t *buf);

// Releases them all.
void foldFree(struct buffer_t *buf);

#endif // NARVAL_FOLD_H_
