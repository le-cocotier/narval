/**
 * @file compile_parse.c
 * @brief Locations and severities in build output: see compile_parse.h.
 * @details A line is searched at every "word start" for something shaped like a
 * location, and the first one whose file the resolver finds wins. The
 * shapes, with the tools that print them:
 *
 *   path:line[:col]         gcc, clang, javac, go, rustc panics, node, pytest, make
 *   path(line[,col])        MSVC, tsc, PHP traces
 *   "path", line N          python, the Sun/IBM C compilers
 *   at path line N          perl         in path on line N    PHP
 *   --> path:line:col       rustc (severity from the "error[E...]:" above it)
 *   file:// URLs, C:\drive\paths, node's "at fn (path:l:c)"
 *   a file's name alone on a line, then "  12:5  error  msg"   eslint
 *
 * Whether the line is an error, a warning or a note comes from the word after
 * the location ("error:", "warning:", the French "erreur :" and "attention :"
 * too, MSVC's "error C2065:"). Without one it is an error (a linker's, a
 * traceback's, go's), except gcc's "In file included from" and make's
 * "*** [Makefile:3: all] Error 1", which are notes.
 */

#include "project/compile_parse.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

// ─── Small helpers ──────────────────────────────────────────────────────────

static int isDigitC(const char c) { return c >= '0' && c <= '9'; }

// A space, or the no-break space (U+00A0) French typography puts before ':'.
static int skipBlank(const char *s) {
  if (*s == ' ' || *s == '\t')
    return 1;
  if ((unsigned char)s[0] == 0xC2 && (unsigned char)s[1] == 0xA0)
    return 2;
  return 0;
}

static const char *skipBlanks(const char *s) {
  int n;
  while ((n = skipBlank(s)) > 0)
    s += n;
  return s;
}

// How long `word` is when `s` starts with it, ignoring case; 0 otherwise.
static size_t ciPrefix(const char *s, const char *word) {
  size_t i;
  for (i = 0; word[i]; i++)
    if (tolower((unsigned char)s[i]) != word[i])
      return 0;
  return i;
}

static int startsWith(const char *s, const char *prefix) {
  return strncmp(s, prefix, strlen(prefix)) == 0;
}

static int containsText(const char *s, const char *needle) {
  return strstr(s, needle) != NULL;
}

static const char *trimLeft(const char *s) {
  while (*s == ' ' || *s == '\t')
    s++;
  return s;
}

// ─── Severity words ─────────────────────────────────────────────────────────

typedef struct {
  const char *word;
  CompileSeverity severity;
} SeverityWord;

// Longest first where one begins with another. French is what gcc prints
// under LANG=fr (erreur, attention, avertissement, remarque).
static const SeverityWord SEVERITY_WORDS[] = {
    {"internal compiler error", COMPILE_SEV_ERROR},
    {"fatal error", COMPILE_SEV_ERROR},
    {"parse error", COMPILE_SEV_ERROR},
    {"erreur fatale", COMPILE_SEV_ERROR},
    {"error", COMPILE_SEV_ERROR},
    {"erreur", COMPILE_SEV_ERROR},
    {"warning", COMPILE_SEV_WARNING},
    {"avertissement", COMPILE_SEV_WARNING},
    {"attention", COMPILE_SEV_WARNING},
    {"warn", COMPILE_SEV_WARNING},
    {"note", COMPILE_SEV_NOTE},
    {"remarque", COMPILE_SEV_NOTE},
    {"remark", COMPILE_SEV_NOTE},
    {"info", COMPILE_SEV_NOTE},
    {"hint", COMPILE_SEV_NOTE},
    {"help", COMPILE_SEV_NOTE},
};

/**
 * @brief The severity a message starts with: a word, then optionally a code
 * ("[E0425]", " C2065", " TS2322"), then a colon. "error: x", "Warning:",
 * "erreur : x", "error C2065: x", "error[E0308]: x".
 * @param consumed Bytes up to and including the colon.
 */
static CompileSeverity leadSeverity(const char *s, int *consumed) {
  size_t i;
  size_t len;
  const char *p;
  const char *q;
  int has_digit;

  s = skipBlanks(s);
  for (i = 0; i < sizeof(SEVERITY_WORDS) / sizeof(SEVERITY_WORDS[0]); i++) {
    len = ciPrefix(s, SEVERITY_WORDS[i].word);
    if (len == 0 || isalpha((unsigned char)s[len]))
      continue;
    p = s + len;
    if (*p == '[') {
      q = strchr(p, ']');
      if (!q)
        continue;
      p = q + 1;
    }
    p = skipBlanks(p);
    if (*p != ':') {
      // "error C2065:" "error TS2322:" "fatal error LNK1104:"
      q = p;
      has_digit = 0;
      while (isalnum((unsigned char)*q)) {
        if (isDigitC(*q))
          has_digit = 1;
        q++;
      }
      if (q == p || !has_digit)
        continue;
      p = skipBlanks(q);
      if (*p != ':')
        continue;
    }
    if (consumed)
      *consumed = (int)(p + 1 - s);
    return SEVERITY_WORDS[i].severity;
  }
  return COMPILE_SEV_NONE;
}

/**
 * @brief The severity of a line with no location: "error: linker command
 * failed", "ld: warning: ...", "PHP Fatal error: ...", rustc's "error[E0308]:".
 */
static CompileSeverity plainSeverity(const char *line) {
  const char *s = trimLeft(line);
  const char *colon;
  CompileSeverity sev;
  size_t i;

  if (startsWith(s, "= "))
    s += 2; // rustc: "= note: ..."
  if (startsWith(s, "PHP "))
    s += 4;
  sev = leadSeverity(s, NULL);
  if (sev != COMPILE_SEV_NONE)
    return sev;
  // One program name first: "ld: error: ...", "clang: error: ...", "make[1]: ...".
  for (i = 0; s[i] && s[i] != ' ' && s[i] != ':' && i < 40; i++)
    ;
  if (s[i] == ':' && s[i + 1] == ' ') {
    colon = s + i + 2;
    if (startsWith(colon, "*** "))
      return COMPILE_SEV_NOTE; // make: *** [all] Error 1
    return leadSeverity(colon, NULL);
  }
  return COMPILE_SEV_NONE;
}

// ─── Locations ──────────────────────────────────────────────────────────────

// Characters a path is made of: no blanks, no punctuation that ends one.
static int isTokenChar(const unsigned char c) {
  return c > ' ' && c != 0x7f && !strchr(":()[]\"'<>,;|*?`", c);
}

static size_t scanToken(const char *s) {
  size_t i = 0;
  // "C:\dir" and "C:/dir": the colon belongs to the drive.
  if (isalpha((unsigned char)s[0]) && s[1] == ':' && (s[2] == '\\' || s[2] == '/'))
    i = 2;
  while (isTokenChar((unsigned char)s[i]))
    i++;
  return i;
}

static int hexValue(const char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

// Copies `n` bytes of a path, decoding %20 and friends for a file:// URL.
static void copyPath(char *dst, size_t size, const char *src, size_t n, int url) {
  size_t o = 0;
  size_t i;
  int hi;
  int lo;
  for (i = 0; i < n && o + 1 < size; i++) {
    if (url && src[i] == '%' && i + 2 < n + 0 && (hi = hexValue(src[i + 1])) >= 0 &&
        (lo = hexValue(src[i + 2])) >= 0) {
      dst[o++] = (char)(hi * 16 + lo);
      i += 2;
    } else {
      dst[o++] = src[i];
    }
  }
  dst[o] = '\0';
}

typedef struct {
  const char *printed;
  size_t printed_len;
  int url;
  int line;
  int col;
  const char *after; // just past the location's own text
} Shape;

static const char *parseInt(const char *s, int *value) {
  long v = 0;
  int digits = 0;
  while (isDigitC(*s) && digits < 9) {
    v = v * 10 + (*s - '0');
    s++;
    digits++;
  }
  while (isDigitC(*s)) // absurdly long: swallow, keep the first nine
    s++;
  *value = (int)v;
  return s;
}

// What may follow a "path:12:5" for it to be a location and not a time of day.
static int endsLocation(const char c) {
  return c == '\0' || c == ':' || c == ' ' || c == ')' || c == ',' || c == ']' ||
         c == '\'' || c == '"' || c == '.' || c == '\t';
}

/**
 * @brief Is there a location starting at `s`? Fills `shape` if so.
 */
static int shapeAt(const char *s, Shape *shape) {
  size_t len;
  const char *e;
  const char *q;
  int line;
  int col = 0;

  memset(shape, 0, sizeof(*shape));
  if (startsWith(s, "file://")) {
    s += 7;
    shape->url = 1;
    // file:///C:/x : the slash before the drive isn't part of the path.
    if (s[0] == '/' && isalpha((unsigned char)s[1]) && s[2] == ':')
      s++;
  }
  len = scanToken(s);
  if (len == 0)
    return 0;
  e = s + len;
  shape->printed = s;
  shape->printed_len = len;

  if (*e == ':' && isDigitC(e[1])) { // path:12[:5]
    q = parseInt(e + 1, &line);
    if (*q == ':' && isDigitC(q[1]))
      q = parseInt(q + 1, &col);
    if (!endsLocation(*q))
      return 0;
    shape->line = line;
    shape->col = col;
    shape->after = q;
    return 1;
  }
  if (*e == '(' && isDigitC(e[1])) { // path(12) or path(12,5)
    q = parseInt(e + 1, &line);
    if (*q == ',' && isDigitC(q[1]))
      q = parseInt(q + 1, &col);
    if (*q != ')')
      return 0;
    shape->line = line;
    shape->col = col;
    shape->after = q + 1;
    return 1;
  }
  if (startsWith(e, " line ") && isDigitC(e[6])) { // perl: at x.pl line 3.
    q = parseInt(e + 6, &line);
    shape->line = line;
    shape->after = q;
    return 1;
  }
  if (startsWith(e, " on line ") && isDigitC(e[9])) { // php: in x.php on line 3
    q = parseInt(e + 9, &line);
    shape->line = line;
    shape->after = q;
    return 1;
  }
  return 0;
}

/**
 * @brief `"path", line N`, python's `File "x.py", line 3, in f` and the Sun C
 * compiler's `"x.c", line 12: error: ...`.
 */
static int quotedShapeAt(const char *s, Shape *shape) {
  const char *close;
  int line;
  const char *q;

  if (*s != '"')
    return 0;
  close = strchr(s + 1, '"');
  if (!close || close == s + 1 || !startsWith(close, "\", line ") || !isDigitC(close[8]))
    return 0;
  q = parseInt(close + 8, &line);
  memset(shape, 0, sizeof(*shape));
  shape->printed = s + 1;
  shape->printed_len = (size_t)(close - s - 1);
  shape->line = line;
  shape->after = q;
  return 1;
}

// Where the message starts: past the location's colon and blanks.
static int messageOffset(const char *line, const char *after) {
  const char *p = after;
  if (*p == ':' || *p == ',')
    p++;
  p = skipBlanks(p);
  return (int)(p - line);
}

// A line ending in a stack frame: node's "    at fn (file:1:2)", java's "at A.b(A.java:3)".
static int isFrameLine(const char *line) {
  return startsWith(trimLeft(line), "at ");
}

static int isIncludeLine(const char *line) {
  const char *s = trimLeft(line);
  return startsWith(s, "In file included from") || startsWith(s, "from ");
}

/**
 * @brief Looks for a location in `line`.
 * @return 1 if a file that exists is named there.
 */
static int findLocation(const char *line, CompileResolve resolve, void *ctx,
                        CompileLine *out, const char **after) {
  size_t i;
  char printed[COMPILE_PATH_MAX];
  Shape shape;
  const char prev_chars[] = " \t([\"'<=>@,;";
  const char *at;

  for (i = 0; line[i]; i++) {
    if (i > 0 && !strchr(prev_chars, line[i - 1]))
      continue;
    at = line + i;
    if (!quotedShapeAt(at, &shape) && !shapeAt(at, &shape))
      continue;
    copyPath(printed, sizeof(printed), shape.printed, shape.printed_len, shape.url);
    if (!resolve(printed, 1, out->path, sizeof(out->path), ctx))
      continue;
    out->has_location = 1;
    out->line = shape.line > 0 ? shape.line : 1;
    out->col = shape.col;
    *after = shape.after;
    return 1;
  }
  return 0;
}

/**
 * @brief The severity of "gone.c:12:5: error: x" when no such file exists: the
 * line is still an error to colour and count, only not a place to jump to.
 */
static CompileSeverity unresolvedSeverity(const char *line) {
  size_t i;
  Shape shape;
  const char prev_chars[] = " \t([\"'<=>@,;";

  for (i = 0; line[i]; i++) {
    if (i > 0 && !strchr(prev_chars, line[i - 1]))
      continue;
    if (shapeAt(line + i, &shape) || quotedShapeAt(line + i, &shape))
      return leadSeverity(line + messageOffset(line, shape.after), NULL);
  }
  return COMPILE_SEV_NONE;
}

// ─── Lines ──────────────────────────────────────────────────────────────────

void compileParserInit(CompileParser *p) {
  memset(p, 0, sizeof(*p));
  p->header_severity = COMPILE_SEV_ERROR;
}

/**
 * @brief eslint: "  12:5  error  'x' is not defined  no-undef" under a file's name.
 */
static int eslintItem(const CompileParser *p, const char *line, CompileLine *out) {
  const char *s = line;
  int row;
  int col;
  CompileSeverity sev;

  if (!p->heading[0] || (*s != ' ' && *s != '\t'))
    return 0;
  s = trimLeft(s);
  if (!isDigitC(*s))
    return 0;
  s = parseInt(s, &row);
  if (*s != ':' || !isDigitC(s[1]))
    return 0;
  s = parseInt(s + 1, &col);
  if (*s != ' ')
    return 0;
  s = trimLeft(s);
  if (ciPrefix(s, "error") && !isalpha((unsigned char)s[5]))
    sev = COMPILE_SEV_ERROR;
  else if (ciPrefix(s, "warning") && !isalpha((unsigned char)s[7]))
    sev = COMPILE_SEV_WARNING;
  else
    return 0;
  memcpy(out->path, p->heading, sizeof(out->path));
  out->has_location = 1;
  out->line = row > 0 ? row : 1;
  out->col = col;
  out->severity = sev;
  out->counted = 1;
  out->message = (int)(s - line);
  return 1;
}

int compileParseLine(CompileParser *p, const char *line, CompileResolve resolve,
                     void *ctx, CompileLine *out) {
  const char *after = NULL;
  const char *trimmed;
  int consumed = 0;
  CompileSeverity sev;
  int explicit_severity = 0;
  int rust_arrow;
  size_t len;
  int i;
  int spaced = 0;

  memset(out, 0, sizeof(*out));
  trimmed = trimLeft(line);
  if (!*line) {
    p->heading[0] = '\0';
    return 0;
  }

  if (findLocation(line, resolve, ctx, out, &after)) {
    out->message = messageOffset(line, after);
    sev = leadSeverity(line + out->message, &consumed);
    rust_arrow = startsWith(trimmed, "-->") || startsWith(trimmed, ":::");
    if (sev != COMPILE_SEV_NONE) {
      explicit_severity = 1;
      out->message += 0;
    } else if (rust_arrow) {
      sev = p->header_severity;
    } else if (isIncludeLine(line) || isFrameLine(line) ||
               containsText(line, "*** [") || containsText(line, "recipe for target")) {
      sev = COMPILE_SEV_NOTE;
    } else {
      sev = COMPILE_SEV_ERROR;
    }
    out->severity = sev;
    out->counted = (sev == COMPILE_SEV_ERROR || sev == COMPILE_SEV_WARNING) && !rust_arrow;
    // gcc's column counts tabs as 8: its "path:line:col: severity:" form.
    out->tab8 = explicit_severity && out->col > 0 && !rust_arrow && !isFrameLine(line) &&
                after > line && *after == ':';
    return 1;
  }

  if (eslintItem(p, line, out))
    return 1;

  // Not a location. A file name alone on a line may start an eslint block.
  p->heading[0] = '\0';
  if (*line != ' ' && *line != '\t') {
    len = strlen(line);
    while (len > 0 && line[len - 1] == ' ')
      len--;
    for (i = 0; i < (int)len; i++)
      if (line[i] == ' ')
        spaced = 1;
    if (!spaced && len >= 3 && len < COMPILE_PATH_MAX &&
        (memchr(line, '.', len) || memchr(line, '/', len))) {
      char name[COMPILE_PATH_MAX];
      memcpy(name, line, len);
      name[len] = '\0';
      if (resolve(name, 0, p->heading, sizeof(p->heading), ctx))
        return 0; // remembered; the line itself is just the heading
      p->heading[0] = '\0';
    }
  }

  sev = plainSeverity(line);
  if (sev == COMPILE_SEV_NONE)
    sev = unresolvedSeverity(line);
  out->severity = sev;
  out->counted = sev == COMPILE_SEV_ERROR || sev == COMPILE_SEV_WARNING;
  if (out->counted)
    p->header_severity = sev;
  return 0;
}

// ─── Directories ────────────────────────────────────────────────────────────

int compileParseDirectory(const char *line, char *dir, const size_t dir_size) {
  static const struct {
    const char *phrase;
    int direction;
  } PHRASES[] = {
      {"entering directory", 1},
      {"leaving directory", -1},
      {"on entre dans le r", 1},
      {"on quitte le r", -1},
  };
  size_t i;
  const char *s;
  const char *start;
  const char *end;
  const char *p;
  size_t n;

  for (s = line; *s; s++) {
    for (i = 0; i < sizeof(PHRASES) / sizeof(PHRASES[0]); i++) {
      if (!ciPrefix(s, PHRASES[i].phrase))
        continue;
      // The directory sits between quotes: 'x' `x' "x" or « x ».
      p = s + strlen(PHRASES[i].phrase);
      while (*p && *p != '\'' && *p != '`' && *p != '"' &&
             !((unsigned char)p[0] == 0xC2 && (unsigned char)p[1] == 0xAB))
        p++;
      if (!*p)
        return 0;
      start = p + ((unsigned char)p[0] == 0xC2 ? 2 : 1);
      end = start + strlen(start);
      // Trailing blanks, then the closing quote (' " ` or »), then blanks inside it.
      while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
        end--;
      if (end - start >= 2 && (unsigned char)end[-2] == 0xC2 && (unsigned char)end[-1] == 0xBB)
        end -= 2;
      else if (end > start && (end[-1] == '\'' || end[-1] == '"' || end[-1] == '`'))
        end--;
      while (end > start && end[-1] == ' ')
        end--;
      if (end - start >= 2 && (unsigned char)end[-2] == 0xC2 && (unsigned char)end[-1] == 0xA0)
        end -= 2;
      while (start < end && skipBlank(start) > 0)
        start += skipBlank(start);
      n = (size_t)(end - start);
      if (n == 0 || n >= dir_size)
        return 0;
      memcpy(dir, start, n);
      dir[n] = '\0';
      return PHRASES[i].direction;
    }
  }
  return 0;
}

// ─── Columns ────────────────────────────────────────────────────────────────

// The length in bytes of the UTF-8 character at `s` (1 for anything odd).
static int charBytes(const unsigned char *s) {
  if (s[0] < 0x80)
    return 1;
  if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80)
    return 2;
  if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80)
    return 3;
  if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 &&
      (s[3] & 0xC0) == 0x80)
    return 4;
  return 1;
}

int compileColumnToIndex(const char *raw, const int col, int tab8, const int bytes,
                         int tab_length) {
  const unsigned char *s = (const unsigned char *)raw;
  int chars = 0;  // characters of the raw line before the column
  int display = 0;
  int target = col - 1;
  int consumed_bytes = 0;
  int i;
  int w;
  int x = 0;

  if (col <= 1)
    return 0;
  if (tab_length < 1)
    tab_length = 8;
  if (!raw)
    return target;

  if (tab8) {
    // Display columns: a tab runs to the next multiple of 8.
    while (s[consumed_bytes] && display < target) {
      w = s[consumed_bytes] == '\t' ? 8 - display % 8 : 1;
      if (display + w > target) {
        tab8 = 0; // the column points inside a tab: not counted that way
        break;
      }
      display += w;
      consumed_bytes += charBytes(s + consumed_bytes);
      chars++;
    }
    if (tab8) {
      if (display < target)
        chars += target - display; // past the end of the line
    }
  }
  if (!tab8) {
    chars = 0;
    consumed_bytes = 0;
    if (bytes) {
      while (s[consumed_bytes] && consumed_bytes < target) {
        consumed_bytes += charBytes(s + consumed_bytes);
        chars++;
      }
    } else {
      while (s[consumed_bytes] && chars < target) {
        consumed_bytes += charBytes(s + consumed_bytes);
        chars++;
      }
    }
    if (!s[consumed_bytes] && (bytes ? consumed_bytes : chars) < target)
      chars += target - (bytes ? consumed_bytes : chars); // past the end
  }

  // The row holds the line with its tabs expanded to `tab_length` columns:
  // count what the first `chars` characters become.
  i = 0;
  consumed_bytes = 0;
  while (i < chars && s[consumed_bytes]) {
    if (s[consumed_bytes] == '\t')
      x += tab_length - x % tab_length;
    else
      x++;
    consumed_bytes += charBytes(s + consumed_bytes);
    i++;
  }
  return x + (chars - i); // characters past the raw line's end count one each
}
