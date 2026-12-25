;; ─── PHP ────────────────────────────────────────────────────────────────────
;; (add-package "php") — registers Intelephense for .php files, plus a
;; CTRL-d comment toggle and CTRL-x v to insert a var_dump() with the
;; line it came from.
;;
;; Needs intelephense on PATH: `npm install -g intelephense`.
;;
;; Intelephense is a pure Node.js implementation — it parses PHP itself
;; rather than shelling out to a php binary, so it works even on a machine
;; with no PHP interpreter installed. It's free for the completion/hover/
;; definition/diagnostics features this package uses; some of its other
;; features (e.g. full workspace-wide rename) are licensed separately, but
;; nothing narval's LSP integration calls into needs a license.

(lsp-server "php" "php" "intelephense" "--stdio")
(lsp-server-install "intelephense" "any" "npm install -g intelephense")

(define (php--line-starts-with? s prefix)
  (let ((s-len (string-length s)) (p-len (string-length prefix)))
    (and (>= s-len p-len) (string=? (substring s 0 p-len) prefix))))

(define (php--insert-string s i)
  (if (< i (string-length s))
      (begin
        (editor-insert-char (string (string-ref s i)))
        (php--insert-string s (+ i 1)))))

;; Plain recursion rather than (dotimes ...) — dotimes' body currently
;; only reliably calls raw C builtins, not user-defined Lisp lambdas like
;; editor-delete-next-char, so it silently stops after the first
;; iteration here.
(define (php--delete-n-chars n)
  (if (< 0 n)
      (begin
        (editor-delete-next-char)
        (php--delete-n-chars (- n 1)))))

(define (php-toggle-comment)
  (let ((row (cursor-row)))
    (move-cursor-beg-line)
    (if (php--line-starts-with? (line-text row) "// ")
        (php--delete-n-chars (string-length "// "))
        (php--insert-string "// " 0))))

;; CTRL-d under "no-prefix" — bound here (not "user") so this package
;; doesn't depend on load order relative to (add-prefix "user") in the
;; master config. The last argument scopes it to this language's files, so
;; every language package can bind its own CTRL-d side by side.
(map-key "CTRL-d" php-toggle-comment "no-prefix" "php")

;; ─── var_dump ───────────────────────────────────────────────────────────────
;; CTRL-x v opens a new line below and writes a var_dump() already tagged
;; with the line it's on. Unlike the equivalent CTRL-x j in the nodejs
;; package (which has to compute the line number itself, as plain text,
;; since JavaScript has no runtime equivalent), this one uses PHP's own
;; __LINE__ magic constant — evaluated by PHP itself when the line runs,
;; so it stays correct even after the file is edited further and this
;; particular line shifts. Leaves the cursor right after the comma, where
;; the thing you actually want to inspect goes.

(define (php-insert-var-dump)
  (begin
    (move-cursor-end-line)
    (editor-insert-new-line)
    (php--insert-string "var_dump(__LINE__, );" 0)
    ;; land just before the closing "());" — one space back from the end
    (move-cursor "left")
    (move-cursor "left")))

(map-key "v" php-insert-var-dump "user")

;; ─── Syntax highlighting ────────────────────────────────────────────────────
;; The colours for PHP come from the "syntax" package, which this one
;; requires (package.lisp): it is on by default, with no server and no keys.
