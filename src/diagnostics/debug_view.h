#ifndef DEBUG_VIEW_H_
#define DEBUG_VIEW_H_

/**
 * The *debug-log* buffer: the debug log of debug_log.h (CTRL-x h l, or
 * M-x debug-log) shown in a read-only buffer of the editor.
 */

#include "buffer/buffer_types.h"
#include "base/debug_log.h"

// ─── The *debug-log* buffer ─────────────────────────────────────────────────

// Opens (or comes back to) *debug-log* in the active pane, following the
// end, showing `max_level` and more important lines.
void debugLogOpen(LogLevel max_level);
// Called every tick: appends what was logged since to *debug-log* if it's
// open, following the end while the cursor is on the last line.
void debugLogTick(void);
// Shows the next level of detail in *debug-log* (debug -> info -> warn ->
// error -> debug).
void debugLogCycleLevel(void);
// Forgets every kept line and empties *debug-log*.
void debugLogClearBuffer(void);
// The level *debug-log* currently shows.
LogLevel debugLogShownLevel(void);

// Appends to `buf` every line after `after_seq` at `max_level` or more
// important. Returns the seq of the last line looked at (after_seq when
// nothing new), to pass back next time.
unsigned long debugLogAppendTo(Buffer *buf, unsigned long after_seq, LogLevel max_level);

#endif // DEBUG_VIEW_H_
