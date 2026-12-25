/**
 * @file splash.c
 * @brief The start screen: the drawing and the keys to start with, in the
 * largest size the window has room for.
 */

#include "ui/splash.h"
#include "base/galloc.h"
#include "base/utf8.h"
#include "base/utils.h"
#include "buffer/buffer.h"
#include "core/data.h"
#include "core/file_io.h"
#include "core/output.h"
#include "ui/split_screen.h"

#include <string.h>

extern EditorConfig E;

static int s_buffer_id = -1;
// The pane size and the row count splashFit() last left, so that it only
// reads the file again when one of them changed.
static int s_width, s_height, s_rows;

static int isSeparator(const Row *row) {
  return row->size == 2 && row->characters[0].character[0] == '%' &&
         row->characters[1].character[0] == '%';
}

/**
 * @brief Keeps rows [first, end) of `buf`.
 */
static void keepRows(struct buffer_t *buf, const int first, const int end) {
  int i;
  for (i = 0; i < buf->numrows; i++)
    if (i < first || i >= end)
      bufferFreeRow(&buf->row[i]);
  memmove(buf->row, buf->row + first, sizeof(Row) * (size_t)(end - first));
  buf->numrows = end - first;
}

/**
 * @brief The pane showing the splash, or the active one if none does.
 */
static const EditorPane *splashPane(void) {
  int i;
  for (i = 0; i < E.layout.num_panes; i++)
    if (E.layout.panes[i].buffer_id == s_buffer_id)
      return &E.layout.panes[i];
  return splitScreenGetActivePane();
}

void splashFit(void) {
  struct buffer_t *buf = s_buffer_id >= 0 ? bufferFindById(s_buffer_id) : NULL;
  const EditorPane *pane = splashPane();
  int first = 0;
  int end;
  int width;

  if (!buf || !pane)
    return;
  if (pane->width == s_width && pane->height == s_height && buf->numrows == s_rows)
    return;
  editorReloadFrom(buf, buf->fullname);

  for (;;) {
    width = 0;
    for (end = first; end < buf->numrows && !isSeparator(&buf->row[end]); end++)
      if (buf->row[end].size > width)
        width = buf->row[end].size;
    if (end >= buf->numrows)
      break; // the smallest, whether it fits or not
    if (end - first <= pane->height && width + editorGutterWidth(buf) <= pane->width)
      break;
    first = end + 1;
  }
  if (end > first)
    keepRows(buf, first, end);
  s_width = pane->width;
  s_height = pane->height;
  s_rows = buf->numrows;
}

void splashOpen(void) {
  char *path = utilFormat("%s/assets/narval.txt", utilNarvalDir());
  Utf8Char *name = path ? stringToUtf8((unsigned char *)path) : NULL;
  gfree(path);
  if (!name)
    return;
  s_buffer_id = bufferCreate(name, READ_ONLY, FILE_BUFF);
  gfree(name);
  splitScreenGetActivePane()->buffer_id = s_buffer_id;
  s_width = s_height = s_rows = 0;
  splashFit();
}
