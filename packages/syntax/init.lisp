;; ─── Syntax highlighting ────────────────────────────────────────────────────
;; (add-package "syntax") — colours for C, Python, Rust, PHP, JavaScript and
;; TypeScript, LaTeX and BibTeX, YAML, Lisp and Markdown, and nothing else:
;; no language server (so no "install it?" or "start it?" question when a
;; file opens), no key bindings, no comment toggle. It is what lets a file
;; open in colour on a fresh install; the language packages ("c", "python",
;; ...) add their server and keys on top, and load this one first.
;;
;; Every language is the same two steps: (syntax-define-language "ext"
;; line-comment block-open block-close quote-chars) says where comments and
;; strings are, then syntax-add-keyword / syntax-add-type list the words
;; drawn in the theme's "keyword" and "type" colours. Defining an extension
;; again starts its words over, so a package that wants a different list
;; (angular's TypeScript) just defines the extension itself, after this one.
;;
;; Syntax comes from here and nowhere else: to colour another language, add
;; it to your own package the same way (see packages/c/init.lisp for the
;; server end of it).

(define (syntax--keywords ext words)
  (if (null? words)
      #f
      (begin
        (syntax-add-keyword ext (car words))
        (syntax--keywords ext (cdr words)))))

(define (syntax--types ext words)
  (if (null? words)
      #f
      (begin
        (syntax-add-type ext (car words))
        (syntax--types ext (cdr words)))))

;; ─── C ──────────────────────────────────────────────────────────────────────
;; "//" line comments, "/* */" block comments, both '"' and '\'' open a
;; string/char literal.

(define syntax--c-keywords
  (list "if" "else" "while" "for" "do" "switch"
        "case" "break" "#include" "#define" "#if" "#endif" "#ifndef" "continue" "return"
        "goto" "struct" "union" "enum" "typedef" "static"
        "extern" "const" "volatile" "sizeof" "auto" "register"
        "inline" "restrict"))

(define syntax--c-types
  (list "int" "char" "float" "double"
        "void" "long" "short" "unsigned"
        "signed" "bool"))

(define (syntax--c ext)
  (syntax-define-language ext "//" "/*" "*/" "\"'")
  (syntax--keywords ext syntax--c-keywords)
  (syntax--types ext syntax--c-types))

(syntax--c "c")
(syntax--c "h")

;; ─── Python ─────────────────────────────────────────────────────────────────
;; "#" line comments, no block comment — a triple-quoted string is just a
;; string to the language, so block comments stay off. Both quote styles
;; open a string; f-strings and raw strings start with the same quote, so
;; the "f"/"r" prefix is a plain identifier right before it.

(define syntax--python-keywords
  (list "if" "elif" "else" "while" "for" "in" "break" "continue" "return"
        "def" "class" "import" "from" "as" "try" "except" "finally" "raise"
        "with" "lambda" "global" "nonlocal" "pass" "yield" "assert" "del"
        "is" "not" "and" "or" "async" "await" "match" "case" "self"))

(define syntax--python-types
  (list "int" "float" "str" "bool" "list" "dict" "tuple" "set" "frozenset"
        "bytes" "object" "None" "True" "False"))

(syntax-define-language "py" "#" "" "" "\"'")
(syntax--keywords "py" syntax--python-keywords)
(syntax--types "py" syntax--python-types)

;; ─── Rust ───────────────────────────────────────────────────────────────────
;; "//" line comments, "/* */" block comments (Rust's nest, which this
;; generic highlighter doesn't model), both quote styles open a string or
;; char literal.

(define syntax--rust-keywords
  (list "fn" "let" "mut" "if" "else" "while" "loop" "match" "return" "break"
        "continue" "struct" "enum" "impl" "trait" "pub" "use" "mod" "crate"
        "self" "Self" "super" "as" "where" "dyn" "move" "async" "await"
        "unsafe" "extern" "static" "const" "type" "ref" "in" "for"))

(define syntax--rust-types
  (list "i8" "i16" "i32" "i64" "i128" "isize" "u8" "u16" "u32" "u64" "u128"
        "usize" "f32" "f64" "bool" "char" "str" "String" "Vec" "Option"
        "Some" "None" "Result" "Ok" "Err"))

(syntax-define-language "rs" "//" "/*" "*/" "\"'")
(syntax--keywords "rs" syntax--rust-keywords)
(syntax--types "rs" syntax--rust-types)

;; ─── PHP ────────────────────────────────────────────────────────────────────
;; "//" line comments, "/* */" block comments, both quote styles open a
;; string.

(define syntax--php-keywords
  (list "if" "else" "elseif" "endif" "while" "endwhile" "do" "for" "endfor"
        "foreach" "endforeach" "switch" "endswitch" "case" "default" "break"
        "continue" "return" "function" "fn" "class" "interface" "trait"
        "extends" "implements" "abstract" "final" "public" "private"
        "protected" "static" "const" "new" "clone" "instanceof" "throw"
        "try" "catch" "finally" "namespace" "use" "global" "echo" "print"
        "require" "require_once" "include" "include_once" "match" "yield"
        "and" "or" "xor" "isset" "unset" "empty" "list" "as"))

(define syntax--php-types
  (list "int" "float" "string" "bool" "array" "object" "callable" "iterable"
        "void" "mixed" "never" "self" "parent" "null" "true" "false"))

(syntax-define-language "php" "//" "/*" "*/" "\"'")
(syntax--keywords "php" syntax--php-keywords)
(syntax--types "php" syntax--php-types)

;; ─── JavaScript and TypeScript ──────────────────────────────────────────────
;; One word list for the whole family. "//" line comments, "/* */" block
;; comments, and three quote styles: " and ' for plain strings, ` for
;; template literals (a ${...} inside one isn't singled out: the whole
;; backtick span is one string).

(define syntax--js-keywords
  (list "if" "else" "while" "do" "for" "switch" "case" "default" "break"
        "continue" "return" "function" "let" "const" "var" "class" "extends"
        "implements" "interface" "type" "enum" "export" "import" "from" "as"
        "new" "delete" "typeof" "instanceof" "in" "of" "try"
        "catch" "finally" "throw" "async" "await" "yield" "super" "this"
        "static" "readonly" "abstract" "namespace" "declare" "public"
        "private" "protected"))

(define syntax--js-types
  (list "string" "number" "boolean" "any" "void" "never" "unknown" "object"
        "symbol" "bigint" "null" "undefined" "true" "false" "Array"
        "Promise" "Record" "Partial" "Readonly"))

(define (syntax--js ext)
  (syntax-define-language ext "//" "/*" "*/" "\"'`")
  (syntax--keywords ext syntax--js-keywords)
  (syntax--types ext syntax--js-types))

(syntax--js "js")
(syntax--js "mjs")
(syntax--js "cjs")
(syntax--js "jsx")
(syntax--js "ts")
(syntax--js "mts")
(syntax--js "cts")
(syntax--js "tsx")

;; ─── LaTeX and BibTeX ───────────────────────────────────────────────────────
;; The word matcher scans runs of identifier characters wherever they
;; occur, so "section" is lit inside "\section{...}" too, the backslash
;; not being part of the match (the way "#include" works in C).
;; "%" line comments, no block comment, no quote characters.

(define syntax--latex-keywords
  (list "documentclass" "usepackage" "begin" "end" "section" "subsection"
        "subsubsection" "chapter" "part" "paragraph" "item" "label" "ref"
        "cite" "footnote" "caption" "title" "author" "date" "maketitle"
        "tableofcontents" "newcommand" "renewcommand" "input" "include"
        "bibliography" "bibliographystyle"))

(define (syntax--latex ext)
  (syntax-define-language ext "%" "" "" "")
  (syntax--keywords ext syntax--latex-keywords))

(syntax--latex "tex")
(syntax--latex "sty")
(syntax--latex "cls")

;; .bib: entry types and field names rather than control sequences, and
;; real quoted field values.
(define syntax--bib-keywords
  (list "article" "book" "inproceedings" "incollection" "phdthesis"
        "mastersthesis" "techreport" "misc" "unpublished" "proceedings"
        "manual" "booklet" "author" "title" "journal" "year" "volume"
        "number" "pages" "publisher" "editor" "note" "url" "doi" "isbn"
        "month" "address" "organization" "school" "institution"))

(syntax-define-language "bib" "%" "" "" "\"")
(syntax--keywords "bib" syntax--bib-keywords)

;; ─── YAML ───────────────────────────────────────────────────────────────────
;; No real keywords, but the reserved scalars (true/false/null and their
;; aliases) are registered as types. "#" line comments, no block comment,
;; both quote styles open a string.

(define syntax--yaml-constants
  (list "true" "false" "null" "yes" "no" "on" "off" "True" "False" "Null"
        "Yes" "No" "On" "Off" "TRUE" "FALSE" "NULL" "YES" "NO" "ON" "OFF"))

(define (syntax--yaml ext)
  (syntax-define-language ext "#" "" "" "\"'")
  (syntax--types ext syntax--yaml-constants))

(syntax--yaml "yaml")
(syntax--yaml "yml")

;; ─── Lisp ───────────────────────────────────────────────────────────────────
;; A word is a run of [A-Za-z0-9_#], so the '-', '?', '!' in Lisp
;; identifiers end it: the list has "define", not "define-syntax", and a
;; short keyword also lights up the tail of a hyphenated name ("if" in
;; "my-if"). Names that collide with too many identifiers ("block",
;; "return", "values", "error", "assert") are left out. '#' is a word
;; character, so "#t" and "#f" match whole.
;; ";" line comments, "#| |#" block comments (not in Emacs Lisp), only '"'
;; opens a string: "'" is quote in Lisp.

(define syntax--lisp-keywords
  (list "define" "lambda" "let" "letrec" "if" "cond" "case" "when" "unless"
        "begin" "do" "and" "or" "not" "quote" "quasiquote" "unquote"
        "else" "set" "setq" "setf" "progn" "loop" "dolist" "dotimes"
        "flet" "labels" "catch" "throw" "declare"
        "defun" "defmacro" "defvar" "defparameter" "defconstant" "defstruct"
        "defclass" "defmethod" "defgeneric" "defpackage" "deftype"
        "syntax"))

(define syntax--lisp-constants
  (list "#t" "#f" "nil" "true" "false"))

(define (syntax--lisp ext block-open block-close)
  (syntax-define-language ext ";" block-open block-close "\"")
  (syntax--keywords ext syntax--lisp-keywords)
  (syntax--types ext syntax--lisp-constants))

(syntax--lisp "lisp" "#|" "|#")
(syntax--lisp "cl"   "#|" "|#")
(syntax--lisp "scm"  "#|" "|#")
(syntax--lisp "ss"   "#|" "|#")
(syntax--lisp "sld"  "#|" "|#")
(syntax--lisp "el"   ""   "")

;; ─── Markdown ───────────────────────────────────────────────────────────────
;; Built from the generic primitives, not a Markdown parser:
;;   - ``` fenced code blocks are the language's block comment, so a fence
;;     opened above the top of the pane is still drawn as code after a
;;     scroll, and a "# comment" inside one isn't a heading. ~~~ fences
;;     aren't recognized (one delimiter pair per language).
;;   - **bold** and *italic* (also __ and _) are drawn bold and italic, via
;;     syntax-add-span: one row at a time, so emphasis can't span a line
;;     break, and snake_case or "a * b" are left alone.
;;   - `inline code` is the only quote character, drawn as a string. Not '
;;     or ", which are just apostrophes and quotation marks in prose.
;;   - Whole-line rules for headings, quotes, rules and setext underlines.
;;     List lines are left alone: colouring a whole bullet would colour
;;     most of a typical README.

(define (syntax--markdown ext)
  (syntax-define-language ext "" "```" "```" "`")
  ;; Emphasis is drawn as real bold and italic text, the markers dimmed.
  ;; Longer markers first: "**" has to get the chance before "*" does.
  (syntax-add-span ext "**" "**" "bold")
  (syntax-add-span ext "__" "__" "bold")
  (syntax-add-span ext "*" "*" "italic")
  (syntax-add-span ext "_" "_" "italic")
  (syntax-add-line-prefix ext "#" "keyword")
  (syntax-add-line-prefix ext "===" "keyword")
  (syntax-add-line-prefix ext ">" "comment")
  (syntax-add-line-prefix ext "---" "comment")
  (syntax-add-line-prefix ext "***" "comment"))

(syntax--markdown "md")
(syntax--markdown "markdown")
