/**
 * @file snippet.c
 * @brief Snippet parsing, and tabbing through the stops of an inserted one.
 * @details See snippet.h for the grammar and the session's rules.
 */

#include "buffer/snippet.h"

#include "base/galloc.h"
#include "base/utf8.h"
#include "base/utils.h"
#include "buffer/buffer.h"
#include "buffer/buffer_internal.h"
#include "core/data.h"

#include <ctype.h>
#include <string.h>

extern EditorConfig E;

#define SNIPPET_MAX_DEPTH 8

/***********************************************************************************************************************
 *
 *                                                 parsing
 *
 **********************************************************************************************************************/

// A stop while parsing: byte and character offsets into the output.
typedef struct {
  int number;
  int sb, eb;
  int sc, ec;
  int done; // the end is known (its placeholder was parsed)
} ParsedStop;

typedef struct {
  const char *s;
  size_t pos;
  char *out;
  size_t len, cap;
  int chars;
  const char *indent;
  const SnippetVars *vars;
  ParsedStop *stops;
  int nstops, capstops;
  int failed;
} Parser;

static void emit(Parser *p, const char *bytes, const size_t n) {
  size_t i;
  char *grown;
  if (p->failed)
    return;
  if (p->len + n + 1 > p->cap) {
    p->cap = (p->len + n + 1) * 2 + 64;
    grown = grealloc(p->out, p->cap);
    if (!grown) {
      p->failed = 1;
      return;
    }
    p->out = grown;
  }
  memcpy(p->out + p->len, bytes, n);
  p->len += n;
  p->out[p->len] = '\0';
  for (i = 0; i < n; i++)
    if (((unsigned char)bytes[i] & 0xC0) != 0x80)
      p->chars++;
}

static void emitChar(Parser *p, const char c) { emit(p, &c, 1); }

static void emitString(Parser *p, const char *s) { emit(p, s, strlen(s)); }

static ParsedStop *findStop(Parser *p, const int number) {
  int i;
  for (i = 0; i < p->nstops; i++)
    if (p->stops[i].number == number)
      return &p->stops[i];
  return NULL;
}

static ParsedStop *pushStop(Parser *p, const int number) {
  ParsedStop *grown;
  ParsedStop *stop;
  if (p->nstops >= p->capstops) {
    p->capstops = p->capstops ? p->capstops * 2 : 8;
    grown = grealloc(p->stops, (size_t)p->capstops * sizeof(ParsedStop));
    if (!grown) {
      p->failed = 1;
      return NULL;
    }
    p->stops = grown;
  }
  stop = &p->stops[p->nstops++];
  stop->number = number;
  stop->sb = stop->eb = (int)p->len;
  stop->sc = stop->ec = p->chars;
  stop->done = 0;
  return stop;
}

// A repeated $n: the first one's text, if it is complete already.
static void emitMirror(Parser *p, const ParsedStop *first) {
  char *copy;
  size_t n;
  if (!first->done)
    return;
  n = (size_t)(first->eb - first->sb);
  if (n == 0)
    return;
  copy = galloc(n + 1);
  if (!copy) {
    p->failed = 1;
    return;
  }
  memcpy(copy, p->out + first->sb, n);
  copy[n] = '\0';
  emit(p, copy, n);
  gfree(copy);
}

// What a $VARIABLE stands for, or NULL (unknown, or nothing to give).
static const char *variableValue(Parser *p, const char *name, char *scratch, const size_t scratch_size) {
  const char *dot;
  size_t n;
  if (!p->vars)
    return NULL;
  if (strcmp(name, "TM_FILENAME") == 0)
    return p->vars->filename;
  if (strcmp(name, "TM_FILEPATH") == 0)
    return p->vars->filepath;
  if (strcmp(name, "TM_DIRECTORY") == 0)
    return p->vars->directory;
  if (strcmp(name, "TM_FILENAME_BASE") == 0 && p->vars->filename) {
    dot = strrchr(p->vars->filename, '.');
    n = dot && dot != p->vars->filename ? (size_t)(dot - p->vars->filename) : strlen(p->vars->filename);
    if (n >= scratch_size)
      n = scratch_size - 1;
    memcpy(scratch, p->vars->filename, n);
    scratch[n] = '\0';
    return scratch;
  }
  return NULL;
}

static void parseSequence(Parser *p, int depth, int in_brace);

// Skips a ${...} whose body this parser doesn't interpret (a transform),
// the cursor being just after "${".
static void skipBraced(Parser *p) {
  int nest = 1;
  while (p->s[p->pos] && nest > 0) {
    if (p->s[p->pos] == '\\' && p->s[p->pos + 1])
      p->pos++;
    else if (p->s[p->pos] == '{')
      nest++;
    else if (p->s[p->pos] == '}')
      nest--;
    p->pos++;
  }
}

// ${n:placeholder}: the stop covers what the placeholder expands to.
static void parsePlaceholder(Parser *p, const int number, const int depth) {
  ParsedStop *stop;
  ParsedStop *existing = findStop(p, number);
  size_t save_len = p->len;
  int save_chars = p->chars;
  int save_stops = p->nstops;
  int index;
  if (existing) {
    // The same number again: a mirror. Its own placeholder text is dropped.
    parseSequence(p, depth + 1, 1);
    if (p->s[p->pos] == '}')
      p->pos++;
    if (!p->failed) {
      p->len = save_len;
      p->chars = save_chars;
      p->nstops = save_stops;
      p->out[p->len] = '\0';
      emitMirror(p, findStop(p, number));
    }
    return;
  }
  stop = pushStop(p, number);
  if (!stop)
    return;
  index = (int)(stop - p->stops);
  parseSequence(p, depth + 1, 1);
  if (p->s[p->pos] == '}')
    p->pos++;
  stop = &p->stops[index]; // the array may have grown meanwhile
  stop->eb = (int)p->len;
  stop->ec = p->chars;
  stop->done = 1;
}

// ${n|one,two,three|}: the first choice stands in.
static void parseChoice(Parser *p, const int number) {
  ParsedStop *stop = findStop(p, number);
  int index;
  int first = 1;
  int mirror = stop != NULL;
  size_t save_len = p->len;
  int save_chars = p->chars;
  if (!mirror) {
    stop = pushStop(p, number);
    if (!stop)
      return;
  }
  index = (int)(stop - p->stops);
  while (p->s[p->pos] && !(p->s[p->pos] == '|' && p->s[p->pos + 1] == '}')) {
    if (p->s[p->pos] == ',') {
      first = 0;
      p->pos++;
      continue;
    }
    if (p->s[p->pos] == '\\' && p->s[p->pos + 1]) {
      p->pos++;
    }
    if (first)
      emitChar(p, p->s[p->pos]);
    p->pos++;
  }
  if (p->s[p->pos] == '|')
    p->pos += 2;
  if (mirror) {
    p->len = save_len;
    p->chars = save_chars;
    p->out[p->len] = '\0';
    emitMirror(p, findStop(p, number));
    return;
  }
  stop = &p->stops[index];
  stop->eb = (int)p->len;
  stop->ec = p->chars;
  stop->done = 1;
}

// A variable: its value, or else its placeholder text (or nothing).
static void parseVariable(Parser *p, const int depth, const int braced) {
  char name[64];
  char scratch[256];
  size_t n = 0;
  const char *value;
  size_t save_len;
  int save_chars;
  int save_stops;
  int has_default = 0;
  while (isalnum((unsigned char)p->s[p->pos]) || p->s[p->pos] == '_') {
    if (n < sizeof(name) - 1)
      name[n++] = p->s[p->pos];
    p->pos++;
  }
  name[n] = '\0';
  value = variableValue(p, name, scratch, sizeof(scratch));
  if (!braced) {
    if (value)
      emitString(p, value);
    return;
  }
  save_len = p->len;
  save_chars = p->chars;
  save_stops = p->nstops;
  if (p->s[p->pos] == ':') {
    p->pos++;
    has_default = 1;
    parseSequence(p, depth + 1, 1);
  } else if (p->s[p->pos] == '/') {
    p->pos++;
    skipBraced(p);
    if (value)
      emitString(p, value);
    return;
  }
  if (p->s[p->pos] == '}')
    p->pos++;
  if (value && value[0]) {
    if (has_default) {
      p->len = save_len;
      p->chars = save_chars;
      p->nstops = save_stops;
      p->out[p->len] = '\0';
    }
    emitString(p, value);
  }
}

static int readNumber(Parser *p) {
  int n = 0;
  while (isdigit((unsigned char)p->s[p->pos])) {
    if (n < 100000)
      n = n * 10 + (p->s[p->pos] - '0');
    p->pos++;
  }
  return n;
}

// The cursor is on a '$'.
static void parseDollar(Parser *p, const int depth) {
  int number;
  ParsedStop *stop;
  unsigned char c = (unsigned char)p->s[p->pos + 1];
  if (isdigit(c)) {
    p->pos++;
    number = readNumber(p);
    stop = findStop(p, number);
    if (stop)
      emitMirror(p, stop);
    else if ((stop = pushStop(p, number)) != NULL)
      stop->done = 1;
    return;
  }
  if (isalpha(c) || c == '_') {
    p->pos++;
    parseVariable(p, depth, 0);
    return;
  }
  if (c == '{') {
    c = (unsigned char)p->s[p->pos + 2];
    if (isdigit(c)) {
      p->pos += 2;
      number = readNumber(p);
      if (p->s[p->pos] == ':') {
        p->pos++;
        parsePlaceholder(p, number, depth);
      } else if (p->s[p->pos] == '|') {
        p->pos++;
        parseChoice(p, number);
      } else {
        if (p->s[p->pos] == '/') {
          p->pos++;
          skipBraced(p);
        } else if (p->s[p->pos] == '}') {
          p->pos++;
        }
        stop = findStop(p, number);
        if (stop)
          emitMirror(p, stop);
        else if ((stop = pushStop(p, number)) != NULL)
          stop->done = 1;
      }
      return;
    }
    if (isalpha(c) || c == '_') {
      p->pos += 2;
      parseVariable(p, depth, 1);
      return;
    }
  }
  emitChar(p, '$');
  p->pos++;
}

static void parseSequence(Parser *p, const int depth, const int in_brace) {
  const char *s = p->s;
  size_t n;
  if (depth > SNIPPET_MAX_DEPTH) {
    p->failed = 1;
    return;
  }
  while (s[p->pos] && !p->failed) {
    if (in_brace && s[p->pos] == '}')
      return;
    if (s[p->pos] == '\\' && (s[p->pos + 1] == '$' || s[p->pos + 1] == '}' || s[p->pos + 1] == '\\')) {
      emitChar(p, s[p->pos + 1]);
      p->pos += 2;
    } else if (s[p->pos] == '$') {
      parseDollar(p, depth);
    } else if (s[p->pos] == '\n') {
      emitChar(p, '\n');
      if (p->indent)
        emitString(p, p->indent);
      p->pos++;
    } else {
      n = 1;
      while (((unsigned char)s[p->pos + n] & 0xC0) == 0x80)
        n++;
      emit(p, s + p->pos, n);
      p->pos += n;
    }
  }
}

int snippetParse(const char *src, const char *indent, const SnippetVars *vars, Snippet *out) {
  Parser p;
  int i;
  int k;
  int number;
  int final_index = -1;
  int last_number = 0;
  memset(&p, 0, sizeof(p));
  memset(out, 0, sizeof(*out));
  p.s = src ? src : "";
  p.indent = indent;
  p.vars = vars;
  emit(&p, "", 0); // allocates the output even for an empty snippet
  parseSequence(&p, 0, 0);
  if (p.failed) {
    gfree(p.out);
    gfree(p.stops);
    return 0;
  }

  out->text = p.out;
  out->length = p.chars;
  // Tab order: 1, 2, 3 ... then $0 (made up at the end of the text if absent).
  out->stops = galloc(((size_t)p.nstops + 1) * sizeof(SnippetStop));
  if (!out->stops) {
    gfree(p.out);
    gfree(p.stops);
    memset(out, 0, sizeof(*out));
    return 0;
  }
  for (k = 0; k < p.nstops; k++) {
    number = -1;
    for (i = 0; i < p.nstops; i++)
      if (p.stops[i].number > last_number && (number < 0 || p.stops[i].number < number))
        number = p.stops[i].number;
    if (number < 0)
      break;
    for (i = 0; i < p.nstops; i++)
      if (p.stops[i].number == number) {
        out->stops[out->count].number = number;
        out->stops[out->count].start = p.stops[i].sc;
        out->stops[out->count].end = p.stops[i].ec;
        out->count++;
      }
    last_number = number;
  }
  for (i = 0; i < p.nstops; i++)
    if (p.stops[i].number == 0)
      final_index = i;
  out->stops[out->count].number = 0;
  out->stops[out->count].start = final_index >= 0 ? p.stops[final_index].sc : p.chars;
  out->stops[out->count].end = final_index >= 0 ? p.stops[final_index].ec : p.chars;
  out->count++;
  gfree(p.stops);
  return 1;
}

void snippetFree(Snippet *snippet) {
  gfree(snippet->text);
  gfree(snippet->stops);
  memset(snippet, 0, sizeof(*snippet));
}

/***********************************************************************************************************************
 *
 *                                                 the active snippet
 *
 **********************************************************************************************************************/

void snippetFreeSession(SnippetSession *session) {
  gfree(session->stops);
  memset(session, 0, sizeof(*session));
}

void snippetEnd(void) { snippetFreeSession(&E.snippet); }

int snippetActive(const struct buffer_t *buf) {
  return buf && E.snippet.active && E.snippet.buffer_id == buf->buffer_id;
}

// Where character offset `offset` of text inserted at (row, col) lands.
static SnippetPos posAfter(const char *text, int offset, int row, int col) {
  const unsigned char *c = (const unsigned char *)text;
  SnippetPos pos;
  while (*c && offset > 0) {
    if (*c == '\n') {
      row++;
      col = 0;
    } else if ((*c & 0xC0) != 0x80) {
      col++;
    }
    c++;
    while ((*c & 0xC0) == 0x80)
      c++;
    offset--;
  }
  pos.row = row;
  pos.col = col;
  return pos;
}

static int posBefore(const SnippetPos a, const SnippetPos b) {
  return a.row < b.row || (a.row == b.row && a.col < b.col);
}

static int posEqual(const SnippetPos a, const SnippetPos b) { return a.row == b.row && a.col == b.col; }

// Puts the cursor in stop `index`: its placeholder selected, or the cursor
// at the empty stop. The last stop ends the session.
static void gotoStop(struct buffer_t *buf, const int index) {
  SnippetRange stop = E.snippet.stops[index];
  int last = index == E.snippet.count - 1;
  if (stop.end.row >= buf->numrows)
    stop.end.row = buf->numrows > 0 ? buf->numrows - 1 : 0;
  if (stop.start.row >= buf->numrows)
    stop.start.row = stop.end.row;
  if (buf->numrows > 0 && stop.end.col > buf->row[stop.end.row].size)
    stop.end.col = buf->row[stop.end.row].size;
  if (buf->numrows > 0 && stop.start.col > buf->row[stop.start.row].size)
    stop.start.col = buf->row[stop.start.row].size;
  buf->y = stop.end.row;
  buf->x = stop.end.col;
  if (!posEqual(stop.start, stop.end)) {
    buf->mark_active = 1;
    buf->mark_y = stop.start.row;
    buf->mark_x = stop.start.col;
  } else {
    buf->mark_active = 0;
  }
  E.snippet.current = index;
  if (last)
    snippetEnd();
}

/**
 * @brief Starts the session for `snippet`, whose text was just inserted at (row, col).
 */
static void snippetBegin(struct buffer_t *buf, const int row, const int col, const Snippet *snippet) {
  int i;
  SnippetRange *stops;
  snippetEnd();
  stops = galloc((size_t)snippet->count * sizeof(SnippetRange));
  if (!stops)
    return;
  for (i = 0; i < snippet->count; i++) {
    stops[i].start = posAfter(snippet->text, snippet->stops[i].start, row, col);
    stops[i].end = posAfter(snippet->text, snippet->stops[i].end, row, col);
  }
  E.snippet.stops = stops;
  E.snippet.count = snippet->count;
  E.snippet.buffer_id = buf->buffer_id;
  E.snippet.active = 1;
  E.snippet.undo_count = buf->undo_stack.count;
  gotoStop(buf, 0);
}

// The leading blanks of `row`, up to column `limit`.
static char *indentOf(const Row *row, const int limit) {
  char *indent;
  int i;
  int n = 0;
  indent = galloc((size_t)(limit > 0 ? limit : 0) + 1);
  if (!indent)
    return NULL;
  for (i = 0; i < limit && i < row->size; i++) {
    if (row->characters[i].character[0] != ' ' && row->characters[i].character[0] != '\t')
      break;
    indent[n++] = (char)row->characters[i].character[0];
  }
  indent[n] = '\0';
  return indent;
}

int snippetInsert(struct buffer_t *buf, int start_row, int start_col, const int end_row, const int end_col,
                  const char *src) {
  Snippet snippet;
  SnippetVars vars;
  char *indent = NULL;
  char *full = NULL;
  char *slash;
  char *filename = NULL;
  char *directory = NULL;
  Utf8Char empty[1];
  int row = start_row;
  int col = start_col;
  if (!buf || !src || buf->state == READ_ONLY || buf->type == TERMINAL_BUFF)
    return 0;
  if (buf->numrows == 0) {
    // bufferApplyTextEdit() works on existing rows.
    memset(empty, 0, sizeof(empty));
    bufferInsertRow(buf, 0, empty, 0);
  }
  // The same clamping bufferApplyTextEdit() does, so that the stops are computed for where the text really lands.
  if (row < 0)
    row = 0;
  if (row >= buf->numrows)
    row = buf->numrows - 1;
  if (col < 0)
    col = 0;
  if (col > buf->row[row].size)
    col = buf->row[row].size;
  start_row = row;
  start_col = col;
  indent = indentOf(&buf->row[row], col);

  memset(&vars, 0, sizeof(vars));
  if (buf->fullname) {
    full = (char *)utf8ToString(buf->fullname);
    if (full) {
      vars.filepath = full;
      slash = strrchr(full, '/');
      if (slash) {
        filename = gstrdup(slash + 1);
        directory = gstrdup(full);
        if (directory)
          directory[slash - full] = '\0';
      }
      vars.filename = filename;
      vars.directory = directory;
    }
  }
  if (!snippetParse(src, indent, &vars, &snippet)) {
    gfree(indent);
    gfree(full);
    gfree(filename);
    gfree(directory);
    return 0;
  }
  gfree(indent);
  gfree(full);
  gfree(filename);
  gfree(directory);

  snippetEnd(); // its stops would be adjusted for this very edit
  buf->undo_group_open = 0; // a step of its own: it doesn't merge into the typing before it
  bufferApplyTextEdit(buf, start_row, start_col, end_row, end_col, snippet.text);
  buf->undo_group_open = 0;
  if (snippet.count > 1) {
    snippetBegin(buf, start_row, start_col, &snippet);
  } else {
    // No stop to visit: the cursor goes where $0 is (the end of the text).
    SnippetPos end = posAfter(snippet.text, snippet.stops[0].start, start_row, start_col);
    buf->y = end.row;
    buf->x = end.col;
    buf->mark_active = 0;
  }
  snippetFree(&snippet);
  return 1;
}

int snippetNext(struct buffer_t *buf) {
  if (!snippetActive(buf) || E.snippet.current + 1 >= E.snippet.count)
    return 0;
  gotoStop(buf, E.snippet.current + 1);
  return 1;
}

int snippetPrev(struct buffer_t *buf) {
  if (!snippetActive(buf) || E.snippet.current == 0)
    return 0;
  gotoStop(buf, E.snippet.current - 1);
  return 1;
}

// Is the cursor still inside the stop the snippet put it in, and the text
// unchanged by anything the stops couldn't follow?
static int stillInStop(struct buffer_t *buf) {
  SnippetRange *stop;
  SnippetPos cursor;
  if (buf->undo_stack.count != E.snippet.undo_count || buf->redo_stack.count != 0)
    return 0;
  stop = &E.snippet.stops[E.snippet.current];
  cursor.row = buf->y;
  cursor.col = buf->x;
  return !posBefore(cursor, stop->start) && !posBefore(stop->end, cursor);
}

int snippetHandleKey(struct buffer_t *buf, const char *key) {
  int forward;
  if (!snippetActive(buf))
    return 0;
  forward = strcmp(key, "TAB") == 0;
  if (!forward && strcmp(key, "SHIFT-TAB") != 0)
    return 0;
  if (!stillInStop(buf)) {
    snippetEnd();
    return 0;
  }
  if (forward)
    snippetNext(buf);
  else if (!snippetPrev(buf))
    gotoStop(buf, 0); // already on the first: just select it again
  return 1;
}

int snippetReplaceSelection(struct buffer_t *buf) {
  SnippetRange *stop;
  if (!snippetActive(buf) || !buf->mark_active || !stillInStop(buf))
    return 0;
  stop = &E.snippet.stops[E.snippet.current];
  if (posEqual(stop->start, stop->end) || buf->y != stop->end.row || buf->x != stop->end.col ||
      buf->mark_y != stop->start.row || buf->mark_x != stop->start.col)
    return 0;
  buf->mark_active = 0;
  bufferDeleteRegion(buf, stop->start.row, stop->start.col, stop->end.row, stop->end.col);
  return 1;
}

/***********************************************************************************************************************
 *
 *                                                 following the edits
 *
 **********************************************************************************************************************/

// `pos` after `text` (nl newlines, tail characters after the last one — or
// all of them without a newline) was inserted at (row, col). A position
// exactly at the insertion moves unless `stay`.
static void shiftForInsert(SnippetPos *pos, const int row, const int col, const int nl, const int tail,
                           const int stay) {
  if (pos->row < row || (pos->row == row && pos->col < col))
    return;
  if (pos->row == row && pos->col == col && stay)
    return;
  if (pos->row == row) {
    if (nl == 0) {
      pos->col += tail;
    } else {
      pos->col = tail + (pos->col - col);
      pos->row += nl;
    }
  } else {
    pos->row += nl;
  }
}

// `pos` after [(r1, c1), (r2, c2)) was deleted.
static void shiftForDelete(SnippetPos *pos, const int r1, const int c1, const int r2, const int c2) {
  if (pos->row < r1 || (pos->row == r1 && pos->col <= c1))
    return;
  if (pos->row < r2 || (pos->row == r2 && pos->col <= c2)) {
    pos->row = r1;
    pos->col = c1;
    return;
  }
  if (pos->row == r2) {
    pos->col = c1 + (pos->col - c2);
    pos->row = r1;
  } else {
    pos->row -= r2 - r1;
  }
}

static void textShape(const char *text, int *newlines, int *tail) {
  const unsigned char *c;
  *newlines = 0;
  *tail = 0;
  for (c = (const unsigned char *)text; c && *c; c++) {
    if (*c == '\n') {
      (*newlines)++;
      *tail = 0;
    } else if ((*c & 0xC0) != 0x80) {
      (*tail)++;
    }
  }
}

void snippetNoteEdit(struct buffer_t *buf, const UndoKind kind, const int row, const int col, const char *text) {
  int i;
  int nl = 0;
  int tail = 0;
  int r2 = row;
  int c2 = col;
  int is_insert = 1;
  int empty;
  SnippetRange *range;
  if (!snippetActive(buf))
    return;
  switch (kind) {
  case UNDO_INSERT_CHAR:
    nl = 0;
    tail = 1;
    break;
  case UNDO_SPLIT_LINE:
    nl = 1;
    tail = 0;
    break;
  case UNDO_INSERT_TEXT:
    textShape(text, &nl, &tail);
    break;
  case UNDO_DELETE_CHAR:
    is_insert = 0;
    c2 = col + 1;
    break;
  case UNDO_JOIN_LINE:
    is_insert = 0;
    r2 = row + 1;
    c2 = 0;
    break;
  case UNDO_DELETE_TEXT:
    is_insert = 0;
    textShape(text, &nl, &tail);
    r2 = row + nl;
    c2 = nl == 0 ? col + tail : tail;
    break;
  case UNDO_INSERT_ROW:
    // A row appended at the end: nothing moves.
    E.snippet.undo_count = buf->undo_stack.count;
    return;
  }
  for (i = 0; i < E.snippet.count; i++) {
    range = &E.snippet.stops[i];
    if (is_insert) {
      // Typing at the edge of the current stop stays inside it: its start
      // holds still, its end moves on. Any other stop is pushed along, except
      // that text added right at the end of a non-empty one is not part of it.
      empty = posEqual(range->start, range->end);
      shiftForInsert(&range->start, row, col, nl, tail, i == E.snippet.current);
      shiftForInsert(&range->end, row, col, nl, tail, i != E.snippet.current && !empty);
    } else {
      shiftForDelete(&range->start, row, col, r2, c2);
      shiftForDelete(&range->end, row, col, r2, c2);
    }
  }
  E.snippet.undo_count = buf->undo_stack.count;
}
