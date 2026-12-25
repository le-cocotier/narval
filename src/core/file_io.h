#ifndef FILE_IO_H_
#define FILE_IO_H_
#include "base/text_types.h"
#include "buffer/buffer_types.h"
#include <stdio.h>
#include <stdlib.h>

// The whole file as Utf8Chars (ending in END_OF_STRING), or NULL if it can't
// be opened (the caller then starts a new file). Dies on out of memory.
Utf8Char* utf8ReadFile(const Utf8Char* file_name);

void editorOpen(struct buffer_t *buffer);

// Replaces the buffer's content with the file at `path` (not its own file:
// an autosave copy). Clears undo/redo; dirty ends up 0.
void editorReloadFrom(struct buffer_t *buffer, const Utf8Char *path);

void editorSave();
// The same for `buffer`, whichever pane shows it (or none).
void editorSaveBuffer(struct buffer_t *buffer);

// Files changed on disk by another program. editorOpen() and a save record
// the file's mtime and size; fileCheckDiskChanges(), called from the run
// loop, compares them for the buffers on screen (once a second at most): an
// unmodified buffer is reloaded, a modified one asks first, and a save over
// a newer file asks too.
void fileRememberDiskState(struct buffer_t *buffer);
int fileChangedOnDisk(struct buffer_t *buffer);
void fileCheckDiskChanges(void);
// Re-reads the buffer's file, keeping the cursor where it can. Clears
// undo/redo (its entries describe the old content).
void editorReload(struct buffer_t *buffer);
/**
 * @brief Writes the lines of `buffer` to `fd` as its file holds them: its
 * line endings, its tabs and its NUL bytes. What saving and autosave share.
 * @return 1, or 0 on an error (errno); `fd` stays open.
 */
int fileWriteRows(const struct buffer_t* buffer, FILE* fd);

// Copy of `line` with each tab expanded to spaces up to the next TAB-LENGTH
// stop, or NULL if it has no tabs (use `line` as is). For generated buffers:
// a file's rows keep its tabs.
Utf8Char* expandTabsForLine(const Utf8Char* line, int len, int* out_len);

#endif // FILE_IO_H_
