;; ─── Python ─────────────────────────────────────────────────────────────────
;; (add-package "python") — registers pyright for .py files, plus a
;; CTRL-d line-comment toggle so the package demonstrates more than just
;; LSP wiring. Fork/extend with whatever else your Python workflow needs.
;;
;; Needs pyright-langserver on PATH: `npm install -g pyright`.

(lsp-server "py" "python" "pyright-langserver" "--stdio")
(lsp-server-install "pyright-langserver"
                    "any" "npm install -g pyright"
                    "any" "pipx install pyright")
;; The debugger (F5, with the script's path as the program): debugpy,
;; `pip install debugpy`.
(dap-adapter "py" (if (string=? (system-type) "windows") "python" "python3")
             "-m" "debugpy.adapter")

(define (python--line-starts-with? s prefix)
  (let ((s-len (string-length s)) (p-len (string-length prefix)))
    (and (>= s-len p-len) (string=? (substring s 0 p-len) prefix))))

(define (python--insert-string s i)
  (if (< i (string-length s))
      (begin
        (editor-insert-char (string (string-ref s i)))
        (python--insert-string s (+ i 1)))))

;; Plain recursion rather than (dotimes ...) — dotimes' body currently
;; only reliably calls raw C builtins, not user-defined Lisp lambdas like
;; editor-delete-next-char, so it silently stops after the first
;; iteration here.
(define (python--delete-n-chars n)
  (if (< 0 n)
      (begin
        (editor-delete-next-char)
        (python--delete-n-chars (- n 1)))))

(define (python-toggle-comment)
  (let ((row (cursor-row)))
    (move-cursor-beg-line)
    (if (python--line-starts-with? (line-text row) "# ")
        (python--delete-n-chars (string-length "# "))
        (python--insert-string "# " 0))))

;; CTRL-d under "no-prefix" — bound here (not "user") so this package
;; doesn't depend on load order relative to (add-prefix "user") in the
;; master config. The last argument scopes it to this language's files, so
;; every language package can bind its own CTRL-d side by side.
(map-key "CTRL-d" python-toggle-comment "no-prefix" "py")

;; ─── Syntax highlighting ────────────────────────────────────────────────────
;; The colours for Python come from the "syntax" package, which this one
;; requires (package.lisp): it is on by default, with no server and no keys.
