/**
 * @file jumplist.c
 * @brief The jump list: where LSP jumps came from. See jumplist.h.
 */

#include "project/jumplist.h"

#include "base/galloc.h"
#include "base/utf8.h"
#include "buffer/buffer.h"
#include "core/data.h"
#include "core/editor_op.h"
#include "project/project_search.h"
#include "ui/split_screen.h"

#include <string.h>

extern EditorConfig E;

/***********************************************************************************************************************
 *
 *                                                 the list
 *
 **********************************************************************************************************************/

void jumpListFree(JumpList *list) {
  int i;
  for (i = 0; i < list->count; i++)
    gfree(list->entries[i].path);
  gfree(list->entries);
  memset(list, 0, sizeof(*list));
}

// Removes entry `index`, keeping `pos` on the same entry (or on the one after it, if that was the one removed).
static void removeAt(JumpList *list, const int index) {
  gfree(list->entries[index].path);
  memmove(&list->entries[index], &list->entries[index + 1], sizeof(JumpEntry) * (size_t)(list->count - index - 1));
  list->count--;
  if (list->pos > index)
    list->pos--;
}

// Removes every entry on the same line of the same file.
static void removeSameLine(JumpList *list, const char *path, const int line) {
  int i = 0;
  while (i < list->count) {
    if (list->entries[i].line == line && strcmp(list->entries[i].path, path) == 0)
      removeAt(list, i);
    else
      i++;
  }
}

// Appends an entry; `pos` is not touched.
static void append(JumpList *list, const char *path, const int line, const int col) {
  JumpEntry *grown;
  char *copy;
  if (list->count >= JUMP_LIST_MAX)
    removeAt(list, 0);
  if (list->count >= list->capacity) {
    grown = grealloc(list->entries, sizeof(JumpEntry) * (size_t)(list->capacity ? list->capacity * 2 : 16));
    if (!grown)
      return;
    list->entries = grown;
    list->capacity = list->capacity ? list->capacity * 2 : 16;
  }
  copy = gstrdup(path);
  if (!copy)
    return;
  list->entries[list->count].path = copy;
  list->entries[list->count].line = line;
  list->entries[list->count].col = col;
  list->count++;
}

void jumpListPush(JumpList *list, const char *path, const int line, const int col) {
  int i;
  if (!path || !path[0])
    return;
  // In the middle of the list (after going back): what is ahead is dropped, the entry we are on stays.
  if (list->pos < list->count) {
    for (i = list->pos + 1; i < list->count; i++)
      gfree(list->entries[i].path);
    list->count = list->pos + 1;
  }
  list->pos = list->count; // so removals below don't push it around: it is fixed up at the end
  removeSameLine(list, path, line);
  append(list, path, line, col);
  list->pos = list->count;
}

int jumpListBack(JumpList *list, const char *path, const int line, const int col, JumpEntry *out) {
  if (list->pos >= list->count) {
    if (list->count == 0)
      return 0;
    if (path && path[0]) {
      // At the tip: remember where we are, to come back to it.
      removeSameLine(list, path, line);
      append(list, path, line, col);
      list->pos = list->count - 1;
    } else {
      list->pos = list->count; // not in a file (a list, a terminal): nothing to remember
    }
  }
  if (list->pos <= 0)
    return 0;
  list->pos--;
  *out = list->entries[list->pos];
  return 1;
}

int jumpListForward(JumpList *list, JumpEntry *out) {
  if (list->pos + 1 >= list->count)
    return 0;
  list->pos++;
  *out = list->entries[list->pos];
  return 1;
}

/***********************************************************************************************************************
 *
 *                                                 on the editor
 *
 **********************************************************************************************************************/

// The active pane's buffer, or NULL.
static struct buffer_t *activeBuffer(void) {
  EditorPane *active = splitScreenGetActivePane();
  return active ? bufferFindById(active->buffer_id) : NULL;
}

// The path of a file buffer, galloc'd, or NULL for anything else (a terminal, a list, an unsaved scratch).
static char *filePath(const struct buffer_t *buf) {
  if (!buf || buf->type != FILE_BUFF || !buf->fullname)
    return NULL;
  return (char *)utf8ToString(buf->fullname);
}

void jumpPush(void) {
  struct buffer_t *buf = activeBuffer();
  char *path = filePath(buf);
  if (!path)
    return;
  jumpListPush(&E.jumps, path, buf->y, buf->x);
  gfree(path);
}

int jumpGoto(const char *path, const int line, const int col) {
  const int buffer_id = projectSearchOpenFile(path);
  struct buffer_t *buf;
  if (buffer_id < 0) {
    editorSetStatusMessage("Couldn't open %s", path);
    return 0;
  }
  bufferSwitch(buffer_id);
  buf = bufferFindById(buffer_id);
  if (!buf)
    return 0;
  buf->y = line < 0 ? 0 : (line >= buf->numrows ? (buf->numrows > 0 ? buf->numrows - 1 : 0) : line);
  buf->x = col < 0 ? 0 : col;
  if (buf->numrows > 0 && buf->x > buf->row[buf->y].size)
    buf->x = buf->row[buf->y].size;
  return 1;
}

// Moves to `entry`: its path is copied first, since opening a file can run hooks.
static void goToEntry(const JumpEntry *entry) {
  char *path = gstrdup(entry->path);
  if (!path)
    return;
  jumpGoto(path, entry->line, entry->col);
  gfree(path);
}

void jumpBack(void) {
  struct buffer_t *buf = activeBuffer();
  char *path = filePath(buf);
  JumpEntry entry;
  // Away from a file buffer (a list, a terminal) there is no spot to remember: go back from the tip's last entry.
  if (jumpListBack(&E.jumps, path ? path : "", buf ? buf->y : 0, buf ? buf->x : 0, &entry))
    goToEntry(&entry);
  else
    editorSetStatusMessage("Jump list: nothing behind");
  gfree(path);
}

void jumpForward(void) {
  JumpEntry entry;
  if (jumpListForward(&E.jumps, &entry))
    goToEntry(&entry);
  else
    editorSetStatusMessage("Jump list: nothing ahead");
}
