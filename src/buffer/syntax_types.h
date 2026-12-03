#ifndef NARVAL_SYNTAX_TYPES_H_
#define NARVAL_SYNTAX_TYPES_H_

/**
 * @file syntax_types.h
 * @brief The per-language highlighting rules registered from Lisp: SyntaxWord and LanguageSyntax.
 * @details No include of its own.
 * Split out of data.h, which includes it.
 */

// ── Syntax highlighting: per-language rules ──────────────────────────────────
// One keyword or type name registered via the Lisp `syntax-add-keyword` /
// `syntax-add-type` builtins. is_type picks which of the two theme roles
// (COLOR_KEYWORD vs COLOR_TYPE) an identifier matching `word` renders in —
// see get_color() in syntax_highlighter.c.
typedef struct
{
    char word[32];
    int is_type;
} SyntaxWord;

// A language's highlighting rules for one file extension, registered via
// (syntax-define-language "ext" line-comment block-open block-close
// quote-chars) and built up with repeated syntax-add-keyword/
// syntax-add-type calls — see builtins_syntax.c. highlight_line() in
// syntax_highlighter.c is entirely generic over this: there is nothing
// C-specific left in the highlighter itself, only in whatever the "c"
// package happens to register.
//
// An empty line_comment/block_comment_open/block_comment_close means "this
// language doesn't have that kind of comment at all" (e.g. YAML has no
// block comment) rather than "not configured yet" — the highlighter and
// the cross-row comment-state cache both treat an empty delimiter as
// something that can never match, so there's nothing to special-case at
// the call sites.
typedef struct
{
    char extension[16];
    SyntaxWord* words;
    int num_words;
    int words_cap;

    char line_comment[8];        // e.g. "//" or "#"
    char block_comment_open[8];  // e.g. "/*"
    char block_comment_close[8]; // e.g. "*/"

    // Characters that open a string/char literal, checked one at a time —
    // e.g. "\"'" for PHP/JS (both quote styles), "\"" for languages with
    // only double-quoted strings.
    char quote_chars[8];
    int num_quote_chars;

    // Whole-line rules, checked in order before anything else on a row:
    // a row starting with `prefix` is drawn entirely in `role`'s color.
    // How a diff gets its +/- lines colored (syntax-add-line-prefix).
    struct {
        char prefix[16];
        int role; // a TokenType (syntax_highlighter.h)
    } line_prefixes[12];
    int num_line_prefixes;

    // Inline spans, tried in order where a token can start: `open`, then
    // text on the same row up to `close`, drawn in `role` (the markers in
    // the comment color). Markdown-style flanking: no word character just
    // before `open` or after `close`, no blank just inside either. How
    // Markdown gets **bold** and *italic* (syntax-add-span).
    struct syntax_span_t {
        char open[8];
        char close[8];
        int role; // a TokenType
    } spans[8];
    int num_spans;
} LanguageSyntax;

#endif // NARVAL_SYNTAX_TYPES_H_
