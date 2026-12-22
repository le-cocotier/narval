/**
 * @file builtins_syntax.c
 * @brief Lisp builtins for how text looks
 * @details Theme colors (editor-set-theme-color) and the per-language syntax rules
 * (syntax-define-language and the syntax-add-* family).
 */

#include "builtins/builtins.h"
#include "buffer/buffer.h"
#include "core/editor_op.h"
#include "base/galloc.h"
#include "base/project_files.h"
#include "buffer/syntax_highlighter.h"
#include "core/data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/***********************************************************************************************************************
 *
 *                                                 extern definitions
 *
 **********************************************************************************************************************/

extern EditorConfig E;

/***********************************************************************************************************************
 *
 *                                                 functions definitions
 *
 **********************************************************************************************************************/

// ─── Theme ──────────────────────────────────────────────────────────────────

static const char *const THEME_ROLES[] = {
    "background", "line-cursor-background", "keyword", "type",    "string",
    "comment",    "number",                 "default", "added",   "removed",
    "debug-line-background", "status-bar", "status-bar-background", "status-bar-accent",
    "status-bar-accent-background", "function", "parameter", "property", "constant",
    "highlight-background", "highlight-write-background"};

#define THEME_ROLE_COUNT ((int)(sizeof(THEME_ROLES) / sizeof(THEME_ROLES[0])))

/** @brief The E.theme field a role name stands for, NULL if none. */
static char **themeSlot(const char *role) {
  return !strcmp(role, "background")               ? &E.theme.BACKGROUND_COLOR
         : !strcmp(role, "line-cursor-background") ? &E.theme.LINE_CURSOR_BACKGROUND
         : !strcmp(role, "keyword")                ? &E.theme.COLOR_KEYWORD
         : !strcmp(role, "type")                   ? &E.theme.COLOR_TYPE
         : !strcmp(role, "string")                 ? &E.theme.COLOR_STRING
         : !strcmp(role, "comment")                ? &E.theme.COLOR_COMMENT
         : !strcmp(role, "number")                 ? &E.theme.COLOR_NUMBER
         : !strcmp(role, "default")                ? &E.theme.COLOR_DEFAULT
         : !strcmp(role, "added")                  ? &E.theme.COLOR_ADDED
         : !strcmp(role, "removed")                ? &E.theme.COLOR_REMOVED
         : !strcmp(role, "debug-line-background")  ? &E.theme.DEBUG_LINE_BACKGROUND
         : !strcmp(role, "status-bar")             ? &E.theme.STATUS_BAR_FG
         : !strcmp(role, "status-bar-background")  ? &E.theme.STATUS_BAR_BG
         : !strcmp(role, "status-bar-accent")      ? &E.theme.STATUS_ACCENT_FG
         : !strcmp(role, "status-bar-accent-background") ? &E.theme.STATUS_ACCENT_BG
         : !strcmp(role, "function")               ? &E.theme.COLOR_FUNCTION
         : !strcmp(role, "parameter")              ? &E.theme.COLOR_PARAMETER
         : !strcmp(role, "property")               ? &E.theme.COLOR_PROPERTY
         : !strcmp(role, "constant")               ? &E.theme.COLOR_CONSTANT
         : !strcmp(role, "highlight-background")   ? &E.theme.HIGHLIGHT_BACKGROUND
         : !strcmp(role, "highlight-write-background") ? &E.theme.HIGHLIGHT_WRITE_BACKGROUND
                                                   : NULL;
}

/**
 * @brief (editor-theme-colors) — the current colors as a list of
 * (role r g b), one per role: what editor-set-theme-color takes, so a
 * theme can be put back exactly as it was (the theme preview does this
 * on ESC).
 */
Lisp editorThemeColors(Lisp args, LispError *e, LispContext ctx) {
  Lisp list = lisp_null();
  char **slot;
  const char *p;
  int kind;
  int mode;
  int r;
  int g;
  int b;
  int i;
  (void)args;
  (void)e;
  for (i = THEME_ROLE_COUNT - 1; i >= 0; i--) {
    slot = themeSlot(THEME_ROLES[i]);
    p = slot && *slot ? strchr(*slot, '[') : NULL;
    r = g = b = 0;
    if (!p || sscanf(p + 1, "%d;%d;%d;%d;%d", &kind, &mode, &r, &g, &b) != 5)
      continue;
    list = lisp_cons(lisp_cons(lisp_make_string2(THEME_ROLES[i], ctx),
                               lisp_cons(lisp_make_int(r),
                                         lisp_cons(lisp_make_int(g),
                                                   lisp_cons(lisp_make_int(b), lisp_null(), ctx),
                                                   ctx),
                                         ctx),
                               ctx),
                     list, ctx);
  }
  return list;
}

/**
 * @brief Lisp function to set one theme color
 * @details (editor-set-theme-color role r g b) — role is one of
 * "background", "line-cursor-background", "keyword", "type", "string",
 * "comment", "number", "default", "added", "removed" (diff lines),
 * "debug-line-background" (where the debugger stopped), "status-bar",
 * "status-bar-background", "status-bar-accent" and
 * "status-bar-accent-background" (the status bar), "function", "parameter",
 * "property" and "constant" (the names a language server's semantic tokens
 * colour) and "highlight-background" / "highlight-write-background" (the
 * other uses of the symbol under the cursor); r/g/b
 * are 0-255. Writes straight into
 * E.theme, replacing whatever the fallback (or an earlier-loaded theme package)
 * set — lets a theme be an ordinary package (packages/theme-dark,
 * packages/theme-light, or your own) instead of a hardcoded C palette.
 * @param args Lisp list of 4 arguments: (role r g b)
 * @return lisp_null()
 */
Lisp editorSetThemeColor(Lisp args, LispError *e, LispContext ctx) {
  const char *role = lisp_string(lisp_car(args));
  int r;
  int g;
  int b;
  int is_background;
  char *ansi;
  char **slot;
  args = lisp_cdr(args);
  r = (int)lisp_int(lisp_car(args));
  args = lisp_cdr(args);
  g = (int)lisp_int(lisp_car(args));
  args = lisp_cdr(args);
  b = (int)lisp_int(lisp_car(args));

  is_background = (strstr(role, "background") != NULL);
  ansi = galloc(24); // "\x1b[38;2;255;255;255m" + NUL fits well within this
  snprintf(ansi, 24, "\x1b[%d;2;%d;%d;%dm", is_background ? 48 : 38, r, g, b);

  slot = themeSlot(role);
  if (slot) {
    // Every color is galloc'd (initEditor() copies the fallback ones), so
    // the one replaced here can be freed: a second theme, or a
    // personal-config override, no longer leaks the first.
    gfree(*slot);
    *slot = ansi;
  } else {
    gfree(ansi);
    editorSetStatusMessage("Unknown theme color role: %s", role);
  }

  return lisp_null();
}

/**
 * @brief Finds the LanguageSyntax entry for `ext`, or NULL if none has
 * been registered yet (syntax-add-keyword/syntax-add-type before the
 * matching syntax-define-language do nothing rather than crash — same
 * "register the container first" order as add-prefix before map-key).
 */
static LanguageSyntax *findLanguageByExtension(const char *ext) {
  int i;
  for (i = 0; i < E.number_of_languages; i++)
    if (strcmp(E.languages[i].extension, ext) == 0)
      return &E.languages[i];
  return NULL;
}

/**
 * @brief Lisp function to register a language's syntax-highlighting rules
 * for a file extension
 * @details (syntax-define-language "ext" line-comment block-comment-open
 * block-comment-close quote-chars) — e.g.
 * (syntax-define-language "php" "//" "/\*" "*\/" "\"'"). Any of the four
 * strings can be "" to mean "this language doesn't have that" (YAML has
 * no block comment, so its block-open/close are both ""). Call this once
 * per extension, before any syntax-add-keyword/syntax-add-type calls for
 * it — this is what allocates the entry those look up by name.
 *
 * Re-registering an already-defined extension resets its word list back
 * to empty rather than leaving stale entries from a previous call —
 * harmless in practice (a package only calls this once for its own
 * extension), but means loading the same package twice doesn't leave a
 * duplicated keyword list behind.
 * @param args Lisp list: (extension line-comment block-open block-close
 * quote-chars)
 * @return lisp_null()
 * @note Updates global editor state E (languages array)
 */
Lisp l_syntaxDefineLanguage(Lisp args, LispError *e, LispContext ctx) {
  const char *ext = lisp_string(lisp_car(args));
  const char *line_comment;
  const char *block_open;
  const char *block_close;
  const char *quote_chars;
  LanguageSyntax *lang;
  void *mem;
  int i;
  args = lisp_cdr(args);
  line_comment = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  block_open = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  block_close = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  quote_chars = lisp_string(lisp_car(args));

  lang = findLanguageByExtension(ext);
  if (!lang) {
    mem = grealloc(E.languages, (size_t)(E.number_of_languages + 1) *
                                    sizeof(LanguageSyntax));
    if (!mem)
      return lisp_null();
    E.languages = (LanguageSyntax *)mem;
    lang = &E.languages[E.number_of_languages++];
  } else {
    gfree(lang->words); // re-registering: drop whatever keywords/types it had
  }
  memset(lang, 0, sizeof(*lang));
  strncpy(lang->extension, ext, sizeof(lang->extension) - 1);
  strncpy(lang->line_comment, line_comment, sizeof(lang->line_comment) - 1);
  strncpy(lang->block_comment_open, block_open,
          sizeof(lang->block_comment_open) - 1);
  strncpy(lang->block_comment_close, block_close,
          sizeof(lang->block_comment_close) - 1);

  lang->num_quote_chars = 0;
  for (i = 0; quote_chars[i] != '\0' &&
              lang->num_quote_chars < (int)sizeof(lang->quote_chars) - 1;
       i++)
    lang->quote_chars[lang->num_quote_chars++] = quote_chars[i];

  return lisp_null();
}

/**
 * @brief Shared body for syntax-add-keyword/syntax-add-type — appends one
 * word to `ext`'s LanguageSyntax, growing the array as needed.
 */
static void syntaxAddWord(const char *ext, const char *word,
                          const int is_type) {
  LanguageSyntax *lang = findLanguageByExtension(ext);
  int new_cap;
  void *mem;
  SyntaxWord *w;
  if (!lang)
    return; // no (syntax-define-language "ext" ...) yet — silently no-op,
            // matching map-key's own fallback when its prefix isn't
            // registered yet

  if (lang->num_words >= lang->words_cap) {
    new_cap = lang->words_cap ? lang->words_cap * 2 : 32;
    mem = grealloc(lang->words, (size_t)new_cap * sizeof(SyntaxWord));
    if (!mem)
      return;
    lang->words = (SyntaxWord *)mem;
    lang->words_cap = new_cap;
  }

  w = &lang->words[lang->num_words++];
  memset(w, 0, sizeof(*w));
  strncpy(w->word, word, sizeof(w->word) - 1);
  w->is_type = is_type;
}

/**
 * @brief Lisp function to add one keyword to a registered language
 * @details (syntax-add-keyword "ext" "word") — colors any identifier
 * matching `word` exactly (not a substring/prefix match) with the theme's
 * "keyword" color. Call syntax-define-language for `ext` first; called
 * before that, this silently does nothing.
 * @param args Lisp list: (extension word)
 * @return lisp_null()
 */
Lisp l_syntaxAddKeyword(Lisp args, LispError *e, LispContext ctx) {
  const char *ext = lisp_string(lisp_car(args));
  const char *word;
  args = lisp_cdr(args);
  word = lisp_string(lisp_car(args));
  syntaxAddWord(ext, word, 0);
  return lisp_null();
}

/**
 * @brief Lisp function to add one type name to a registered language
 * @details (syntax-add-type "ext" "word") — same as syntax-add-keyword,
 * but colors with the theme's "type" color instead.
 * @param args Lisp list: (extension word)
 * @return lisp_null()
 */
Lisp l_syntaxAddType(Lisp args, LispError *e, LispContext ctx) {
  const char *ext = lisp_string(lisp_car(args));
  const char *word;
  args = lisp_cdr(args);
  word = lisp_string(lisp_car(args));
  syntaxAddWord(ext, word, 1);
  return lisp_null();
}

/**
 * @brief Lisp function: color a word inside comments
 * @details (syntax-add-comment-word "ext" "word" "role" ["next-role"]) —
 * inside a comment of an `ext` file, `word` is drawn in `role`'s theme
 * color ("keyword", "type", "string", "number", ...) instead of the comment
 * color, and with `next-role`, the word after it too: the doxygen package
 * registers ("@param" "keyword" "type") so the parameter's name stands
 * out. The word must stand alone ("@param" in "@params" doesn't count).
 * Works whether or not syntax-define-language has run for `ext` yet.
 * @return #t, or #f for an unknown role or a word longer than 31 bytes
 */
Lisp l_syntaxAddCommentWord(Lisp args, LispError *e, LispContext ctx) {
  const char *ext;
  const char *word;
  const char *role_name;
  int role;
  int next_role = -1;
  (void)ctx;
  if (!lisp_is_pair(args) || !lisp_is_pair(lisp_cdr(args)) || !lisp_is_pair(lisp_cdr(lisp_cdr(args))) ||
      lisp_type(lisp_car(args)) != LISP_STRING || lisp_type(lisp_car(lisp_cdr(args))) != LISP_STRING ||
      lisp_type(lisp_car(lisp_cdr(lisp_cdr(args)))) != LISP_STRING) {
    *e = LISP_ERROR_ARG_TYPE;
    return lisp_null();
  }
  ext = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  word = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  role_name = lisp_string(lisp_car(args));
  role = syntaxRoleFromName(role_name);
  args = lisp_cdr(args);
  if (lisp_is_pair(args) && lisp_type(lisp_car(args)) == LISP_STRING) {
    next_role = syntaxRoleFromName(lisp_string(lisp_car(args)));
    if (next_role < 0) {
      editorSetStatusMessage("syntax-add-comment-word: unknown role %s", lisp_string(lisp_car(args)));
      return lisp_make_bool(0);
    }
  }
  if (role < 0) {
    editorSetStatusMessage("syntax-add-comment-word: unknown role %s", role_name);
    return lisp_make_bool(0);
  }
  return lisp_make_bool(syntaxAddCommentWord(ext, word, role, next_role));
}

/**
 * @brief Lisp function: color whole lines by how they start
 * @details (syntax-add-line-prefix "ext" "prefix" "role") — in that
 * language, a row starting with "prefix" is drawn entirely in the theme's
 * "role" color: "keyword", "type", "string", "comment", "number",
 * "default", or "added"/"removed" (meant for diffs). Rules are tried in
 * the order they were added, so add longer prefixes ("+++") before shorter
 * ones ("+"). The language must already exist (syntax-define-language).
 * @return #t, or #f if the language is unknown, the role is unknown or the
 * language already has 12 rules
 */
Lisp l_syntaxAddLinePrefix(Lisp args, LispError *e, LispContext ctx) {
  const char *ext = lisp_string(lisp_car(args));
  const char *prefix;
  const char *role_name;
  LanguageSyntax *lang;
  int role;
  (void)e;
  (void)ctx;
  args = lisp_cdr(args);
  prefix = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  role_name = lisp_string(lisp_car(args));

  lang = findLanguageByExtension(ext);
  role = syntaxRoleFromName(role_name);
  if (!lang || role < 0 ||
      lang->num_line_prefixes >= (int)(sizeof(lang->line_prefixes) / sizeof(lang->line_prefixes[0])))
    return lisp_false();
  snprintf(lang->line_prefixes[lang->num_line_prefixes].prefix,
           sizeof(lang->line_prefixes[0].prefix), "%s", prefix);
  lang->line_prefixes[lang->num_line_prefixes].role = role;
  lang->num_line_prefixes++;
  return lisp_true();
}

/**
 * @brief Lisp function: color text between two markers on a row
 * @details (syntax-add-span "ext" "open" "close" "role") — in that
 * language, text from "open" to the next "close" on the same row is drawn
 * in "role", which besides the color roles of syntax-add-line-prefix can
 * be "bold" or "italic"; the markers themselves get the comment color.
 * Markdown-style flanking applies (no word character just outside a
 * marker, no blank just inside), so "snake_case" or "a * b" don't match.
 * Spans are tried in the order they were added: add "**" before "*". The
 * language must already exist (syntax-define-language).
 * @return #t, or #f if the language is unknown, the role is unknown, a
 * marker is empty or too long (7 bytes) or the language already has 8
 * spans
 */
Lisp l_syntaxAddSpan(Lisp args, LispError *e, LispContext ctx) {
  const char *ext = lisp_string(lisp_car(args));
  const char *open;
  const char *close;
  LanguageSyntax *lang;
  int role;
  (void)e;
  (void)ctx;
  args = lisp_cdr(args);
  open = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  close = lisp_string(lisp_car(args));
  args = lisp_cdr(args);
  role = syntaxRoleFromName(lisp_string(lisp_car(args)));

  lang = findLanguageByExtension(ext);
  if (!lang || role < 0 || !*open || !*close ||
      strlen(open) >= sizeof(lang->spans[0].open) || strlen(close) >= sizeof(lang->spans[0].close) ||
      lang->num_spans >= (int)(sizeof(lang->spans) / sizeof(lang->spans[0])))
    return lisp_false();
  strcpy(lang->spans[lang->num_spans].open, open);
  strcpy(lang->spans[lang->num_spans].close, close);
  lang->spans[lang->num_spans].role = role;
  lang->num_spans++;
  return lisp_true();
}

/**
 * @brief Lisp function: highlight a buffer as a given language
 * @details (buffer-set-syntax buffer-id "ext") — the buffer is highlighted
 * with the rules registered for "ext" whatever its name; "" goes back to
 * choosing by file name. For generated buffers like a diff view.
 * @return #t, or #f if there's no such buffer
 */
Lisp l_bufferSetSyntax(Lisp args, LispError *e, LispContext ctx) {
  struct buffer_t *buf;
  (void)e;
  (void)ctx;
  buf = bufferFindById((int)lisp_int(lisp_car(args)));
  if (!buf)
    return lisp_false();
  snprintf(buf->syntax, sizeof(buf->syntax), "%s", lisp_string(lisp_car(lisp_cdr(args))));
  syntaxHighlighterInvalidateAfter(buf, 0);
  return lisp_true();
}

/**
 * @brief Defines this file's builtins in the Lisp environment.
 * @details Called by initBuiltins() (init.c); the name each builtin has in Lisp is the first argument.
 */
void builtinsSyntaxRegisterBuiltins(void) {
  registerBuiltin("editor-set-theme-color", editorSetThemeColor);
  registerBuiltin("editor-theme-colors", editorThemeColors);
  registerBuiltin("syntax-define-language", l_syntaxDefineLanguage);
  registerBuiltin("syntax-add-keyword", l_syntaxAddKeyword);
  registerBuiltin("syntax-add-type", l_syntaxAddType);
  registerBuiltin("syntax-add-comment-word", l_syntaxAddCommentWord);
  registerBuiltin("syntax-add-line-prefix", l_syntaxAddLinePrefix);
  registerBuiltin("syntax-add-span", l_syntaxAddSpan);
  registerBuiltin("buffer-set-syntax", l_bufferSetSyntax);
}
