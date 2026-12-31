;; SETTINGS (CTRL-x c s lists them all, with their defaults). One missing
;; here takes its default.

(define TAB-LENGTH 2)
(define QUIT-TIMES 1)
(define LSP #t)

;; Show a line-number gutter. Width follows the file's line count (min 3
;; digits), and the cursor's own line is drawn brighter than the rest.
(define LINE-NUMBERS #t)

;; which-key style help. With a key prefix pending (e.g. after CTRL-x), the
;; keys available under it appear at the bottom of the screen after a short
;; pause — long enough that fluent chords like CTRL-x CTRL-s don't flash it.
;; At the M-x prompt it lists the commands matching what you've typed.
;; Both settings are read defensively, so a config predating them still
;; loads; omitting either leaves the feature on.
(define WHICH-KEY #t)

;; Show the signature of the function being called, with the current
;; argument highlighted, as soon as "(" or "," is typed in an LSP buffer.
;; CTRL-x p s shows it on demand either way. Omitting this leaves it on.
(define LSP-SIGNATURE-HELP #t)

;; Completions that come with tab stops: accepting `printf` can insert
;; `printf(${1:format})` with the argument selected, TAB / SHIFT-TAB moving
;; between the stops and typing replacing the selected text. Read when a
;; language server starts (restart it after changing it). #f gets the plain
;; names the servers send then. Omitting this leaves it on.
(define LSP-SNIPPETS #t)

;; Mouse: the wheel scrolls the pane under the pointer (3 lines a notch,
;; the cursor rides along only if it would leave the pane) and a left click
;; puts the cursor where you clicked. Dragging selects (the selection is the
;; region: CTRL-w cuts it, ALT-w copies it), a double click selects the word
;; and a triple click the line (dragging after them grows it by words or
;; lines), and Shift+click extends the selection to the pointer. The keys are
;; "WHEEL-UP", "WHEEL-DOWN", "MOUSE-LEFT" and "MOUSE-DRAG" if you'd rather
;; map-key them to something else (see editor-scroll-view, mouse-set-cursor,
;; mouse-position). While it's on, the terminal's own text selection needs
;; Shift held (Option in iTerm2 and Terminal.app), which is also why
;; Shift+click only reaches narval in the GUI window and in terminals that
;; pass it on. Omitting this leaves it on.
(define MOUSE #t)

;; The wheel and the trackpad scroll the way the system is set to (macOS's
;; natural scrolling included). #t turns that around, in narval only.
(define MOUSE-REVERSE-SCROLL #f)

;; Keys with modifiers. Every Alt/Option, Ctrl and Command/Windows key
;; combination has a name for map-key, modifiers in the order
;; CTRL-ALT-SHIFT-SUPER-:
;;   "ALT-x" "ALT-X" (Alt+Shift+x) "ALT-1" "ALT-." "ALT-ENTER" "ALT-SPACE"
;;   "ALT-BACKSPACE" "CTRL-ALT-k" "CTRL-1" "CTRL-." "CTRL-SHIFT-a"
;;   "CTRL-ENTER" "SHIFT-ENTER" "SHIFT-TAB" "CTRL-\\" "CTRL-]"
;;   "CTRL-ARROW-UP" "ALT-ARROW-LEFT" "CTRL-SHIFT-ARROW-RIGHT" "CTRL-HOME"
;;   "ALT-DEL" "CTRL-PAGE-UP" "CTRL-F5" "CTRL-ALT-F12" ...
;; OPTION-, META-, OPT- and Emacs's C-/M-/S- are accepted too ("M-x" is
;; "ALT-x"). An unbound one acts as before: CTRL-ARROW-UP as ARROW-UP, an
;; unbound ALT-a types "a" (so AZERTY's Option+( still gives "{"), ALT-f
;; and ALT-b as ALT-ARROW-RIGHT/LEFT. describe-key (CTRL-x h k) shows
;; what a key is called.
;;
;; SUPER- is Command on a Mac, the Windows key, Super on Linux; CMD-,
;; COMMAND-, WIN- and WINDOWS- mean the same: (map-key "CMD-s" editor-save
;; "no-prefix"). In narval-gui, unbound, Cmd+V pastes, Cmd+Q and Cmd+W
;; (Mac) quit, and the others do nothing. The system keeps some for itself
;; (Cmd+Tab, Cmd+Space, most Win+ shortcuts), and Cmd+H, Cmd+Option+H,
;; Cmd+M and Ctrl+Cmd+F still hide, minimize or go full screen, so don't
;; bind those. A terminal keeps Cmd for itself too: see the README.
;;
;; macOS: Option types special characters (Option+f is "ƒ") unless the
;; terminal sends it as Meta: Terminal.app > Settings > Profiles >
;; Keyboard > "Use Option as Meta key"; iTerm2 > Settings > Profiles >
;; Keys > Left/Right Option key: "Esc+". Then Option+key is ALT-key.
;;
;; Ctrl+1, Ctrl+., Ctrl+Shift+a, Ctrl+Enter only exist where the terminal
;; can report them: narval asks for xterm's modifyOtherKeys (xterm,
;; WezTerm, foot, Ghostty; iTerm2's "Report keys using CSI u" works too)
;; and reads them from the Windows console's key events. Terminal.app and
;; the Linux console can't: there Ctrl+1 is just "1". (define EXTENDED-KEYS
;; #f) stops asking. Omitting this leaves it on.
(define EXTENDED-KEYS #t)

;; narval-gui, narval in a window of its own: the font's size in points,
;; and (GUI-FONT) the font itself, a .ttf, .otf or .ttc file. Without
;; GUI-FONT it uses the bundled DejaVu Sans Mono, else the system's
;; monospace font (Menlo, Consolas, ...). The terminal narval ignores both.
;; Prompt icons (Nerd Font, Powerline) need a Nerd Font as GUI-FONT, or
;; "Symbols Nerd Font Mono" installed or beside it. On Windows write paths
;; with "/", as below, or double the backslashes ("C:\\Fonts\\x.ttf").
(define GUI-FONT-SIZE 14)
;; (define GUI-FONT "/System/Library/Fonts/Menlo.ttc")
;; (define GUI-FONT "C:/Users/me/AppData/Local/Microsoft/Windows/Fonts/VictorMono-Regular.ttf")

;; Lines of output a terminal pane keeps above its screen: older ones are
;; dropped, so a long build or a chatty server doesn't grow narval's memory
;; without end (each line costs about 1 KB). 0 keeps them all. Omitting
;; this means 10000.
(define TERMINAL-SCROLLBACK 10000)

;; Every AUTOSAVE-INTERVAL seconds, files with unsaved changes are copied to
;; ~/.narval/autosave/. Saving (or killing the buffer) removes the copy; after
;; a crash or a closed terminal, opening the file again offers to recover it.
;; 0 turns autosave off. Omitting this means 15.
(define AUTOSAVE-INTERVAL 15)

;; Started in a project without a file, narval reopens what was open there
;; last time: files, cursors and splits. project-switch (CTRL-x p p) does the
;; same. `narval file` just opens the file, and leaves the saved session
;; alone. CTRL-x p S saves the session by hand, CTRL-x p R goes back to the
;; saved one. #f turns it off, here or in a project's .narval/init.lisp.
(define SESSION-RESTORE #t)

;; With a language server (clangd for C), a few things drawn from what it
;; knows about the code. Omitting any of these leaves it on.
;; STICKY-SCROLL: the function (or struct) the top of a pane is inside stays
;; pinned to its first row, so you always see whose body you're reading.
;; BREADCRUMBS: the status bar shows where the cursor is, "point > main".
;; INLINE-DIAGNOSTICS: an error's message after the line it's about.
;; INLAY-HINTS: parameter names before arguments, "add(a: 1, b: 2)".
;; DOCUMENT-HIGHLIGHT: the other uses of the word under the cursor get a
;; background once it has rested on it (another one where it is assigned).
;; SEMANTIC-TOKENS: names coloured by what the server says they are
;; (function, parameter, field, macro, ...) over the syntax highlighter's
;; guess; a deprecated one is struck through. The colours are the theme's
;; "function", "parameter", "property" and "constant" roles, the backgrounds
;; its "highlight-background" and "highlight-write-background".
(define STICKY-SCROLL #t)
(define BREADCRUMBS #t)
;; WORD-COMPLETION: completes a word from the words of the open files and of
;; the project (read in the background, a few milliseconds at a time), so a
;; function is found even where the language server is not: none for the
;; file, still indexing a large project, slow. With a server its items come
;; first and the words fill the rest of the popup; without one the popup only
;; offers, and ENTER stays a newline until CTRL-n / CTRL-p picked an entry.
(define WORD-COMPLETION #t)
(define INLINE-DIAGNOSTICS #t)
(define INLAY-HINTS #t)
(define DOCUMENT-HIGHLIGHT #t)
(define SEMANTIC-TOKENS #t)
;; DEBUG-INLINE-VALUES: while the debugger is paused, the variables' values
;; after the lines that use them, "total += i   total = 3, i = 2".
(define DEBUG-INLINE-VALUES #t)

;; The status bar's segments, in order: the first list after the start of
;; the row, the second flush right. Built in: "buffer" (the active one),
;; "project", "git", "diagnostics" (E2 W1), "macro" (● REC), "debug",
;; "mode", "panes", "breadcrumbs", "buffers" (the other open ones), "kind",
;; "position", "percent", "clock". When the row is too narrow, "buffers"
;; and "breadcrumbs" give way first. Omitting this keeps the default:
;; (status-bar-segments
;;  '("buffer" "git" "diagnostics" "macro" "debug" "mode" "panes" "breadcrumbs" "buffers")
;;  '("kind" "position" "percent"))
;; A segment of your own: a function returning the text ("" hides it),
;; called twice a second at most. It goes before "breadcrumbs" unless you
;; list it yourself:
;; (status-bar-add-segment "selection"
;;   (lambda ()
;;     (let ((r (region-bounds)))
;;       (if (pair? r)
;;           (string-append "Sel " (number->string (+ 1 (- (list-ref r 2) (car r)))) " lines")
;;           ""))))

;; Prefixes need to exist before anything below tries to (map-key ... "user")
;; or "term" — including packages, which load next. A package that tried to
;; bind under a not-yet-registered prefix would silently fall back to
;; "no-prefix" instead (map-key resolves the prefix name to an id right
;; away, at load time, not when the key is actually pressed).
(add-prefix "user")
(add-prefix "term")
(add-prefix "project")
(add-prefix "config")
(add-prefix "help")
(add-prefix "debug")
(add-prefix "debug-view" #t) ; keys inside the *debug* panel
(add-prefix "help-view" #t) ; keys inside *help* and *bindings*
(add-prefix "settings-view" #t) ; keys inside *settings*
(add-prefix "debug-log" #t) ; keys inside *debug-log*
(add-prefix "fold")

;; PACKAGES
;;
;; Bundled packages come with narval (packages/ in its repo) and install.sh
;; puts them in ~/.narval/packages/ — all of the ones named in this file.
;; (add-package "name") loads one, once; a package that isn't installed is
;; reported in the status bar.
;;
;; "package" is the package manager and loads first: it defines
;; use-package, for packages that don't ship with narval. Declare yours in
;; personal-config, e.g.
;;   (use-package "rainbow" "https://example.org/rainbow.git" "v1.2.0")
;; A declared package that's missing is cloned while narval starts, and the
;; exact commit is recorded in personal-config/packages.lock. CTRL-x c l
;; lists every package, with install, update, roll back and remove keys;
;; see packages/package/init.lisp for the rest.
(add-package "package")
(add-package "smart_delimiters")
(add-package "outline")
(add-package "explorer")
(add-package "dired")    ; CTRL-x d, CTRL-x CTRL-j — and CTRL-x c p below
(add-package "git")      ; CTRL-x g: status, stage, commit, push/pull, log, branches
(add-package "dashboard") ; CTRL-x D: the project at a glance, and at startup in a project
(add-package "compile")   ; CTRL-x C: build and task runner, errors to jump to (CTRL-x n / N)

;; Themes: exactly one should be loaded (the second one just overwrites
;; whatever colors the first one set). Fork one as a starting point for
;; your own — see packages/theme-dark/init.lisp for the interface. Bundled:
;; theme-dark, theme-light, theme-nord, theme-gruvbox, theme-dracula,
;; theme-solarized-light.
(add-package "theme-dark")
;; (add-package "theme-light")
;; CTRL-x c t: try every theme live, and keep the one you pick (it wins
;; over the line above from then on).
(add-package "themes")

;; Syntax colours for C, Python, Rust, PHP, JS/TS, LaTeX, YAML, Lisp and
;; Markdown files. Colours only: no language server (so no question about
;; installing or starting one when a file opens), no key bindings. The
;; language packages below add those, and load this one themselves.
(add-package "syntax")

;; Per-language packages: on top of the colours above, each registers its own
;; (lsp-server "ext" "language-id" "command" "arg1" ...) — which spawns
;; that language server the first time a matching file is opened — plus
;; a CTRL-d comment-toggle keybind. See packages/<name>/init.lisp. All
;; bundled, so enabling one is just uncommenting it (or adding the line to
;; personal-config). Calling (lsp-server ...) directly here also works fine
;; for a language with no package of its own yet.
;;
;; When a file's server isn't on PATH, narval offers to install it, if the
;; package says how with
;; (lsp-server-install "command" "os" "shell command" ["os" "shell command"]...)
;; where os is "linux", "darwin", "windows", "unix" (all but Windows) or
;; "any". Of the commands for your system, the first whose own program is
;; installed (npm, brew, apt-get...) is offered; it runs in a terminal pane,
;; *lsp-install*, where a sudo password can be typed. A later call's
;; commands are tried first, so one in personal-config, e.g.
;; (lsp-server-install "pyright-langserver" "any" "pipx install pyright"),
;; is offered instead of the package's.
;; (add-package "c")
;; (add-package "python")   ; needs pyright-langserver on PATH
;; (add-package "rust")     ; needs rust-analyzer on PATH
;; (add-package "php")      ; needs intelephense on PATH — no PHP install required
;; (add-package "latex")    ; digestif ships with TeX Live; texlab is a one-line swap
;; (add-package "yaml")     ; needs yaml-language-server on PATH
;; (add-package "nodejs")   ; needs typescript-language-server + typescript@5
;; (add-package "angular")  ; needs @angular/language-server for .html
;;                          ; templates and typescript-language-server for
;;                          ; .ts (ngserver completes nothing outside a
;;                          ; template). Loads alongside "nodejs" fine.
;; (add-package "lisp")     ; no server needed — highlighting + comment toggle only
;; (add-package "stm32")    ; CTRL-x E: STM32 build, flash, openocd/gdb debug,
;;                          ; serial monitor, clangd for arm-none-eabi (loads "c")
;; (add-package "markdown") ; marksman optional — highlighting, heading outline,
;;                          ; list continuation on ENTER work without it
;;
;; Note on CTRL-d: c/python/rust/php/lisp bind it only for their own file
;; types (map-key's optional last argument, e.g. "py" or (list "c" "h")),
;; so they all work side by side. latex/yaml/nodejs/angular bind it for
;; every file and pick the comment marker from the extension themselves;
;; the last of those loaded is the fallback for files no language package
;; claims.

;; HOOKS
;;
;; (add-hook "event-name" fn) runs fn whenever that event fires. fn must be
;; a lambda or a symbol bound to one (not the '(quoted-list) form map-key
;; uses). Currently fired events:
;;   "buffer-opened" (filename buffer-id) - a file finished loading
;;   "before-save"   (filename)           - about to write buffer to disk
;;   "after-save"    (filename)           - buffer was just written
;;   "lsp-ready"     ()                   - LSP handshake completed
;;   "buffer-killed" (name buffer-id)     - a buffer was killed (CTRL-x k)
;;   "after-init"    ()                   - all of the config has loaded and
;;                                          the startup files are open
;;   "config-reloaded" ()                 - config-reload (CTRL-x c r) has
;;                                          loaded the config again
;;   "compilation-finished" (command exit-code errors warnings)
;;                                        - a command run by CTRL-x C c ended
;;                                          (exit-code is -1 when it was killed)
;;
;; Example: log every save to the status bar.
;; (add-hook "after-save" (lambda (filename) (editor-set-prefix "no-prefix")))

;; Format-on-save. OFF by default and deliberately so: the server formats
;; to ITS style, not yours (clangd defaults to 2-space LLVM style), so
;; enabling this rewrites the indentation of every file you save. Turn it
;; on only if your project has a .clang-format the server will pick up.
;; CTRL-x CTRL-f formats on demand either way.
;; (add-hook "before-save" (lambda (filename) (lsp-format-buffer)))


;; INTROSPECTION
;;
;; (line-text [row]) returns the text of the given (or current) line as a
;; string, (cursor-row) / (cursor-col) return the cursor's position,
;; (buffer-line-count) the number of lines, (buffer-filename) the current
;; buffer's absolute path. These let Lisp functions make real decisions
;; instead of only moving the cursor blindly.

;; FUNCTIONS

;; Body wrapped in (begin ...) so both forms actually run in sequence —
;; without it, "(move-cursor "right")" (evaluating to a boolean) got
;; treated as an operator applied to "(editor-delete-previous-char)"'s
;; result instead of two statements. That silently worked when this was
;; only ever invoked directly as a keybind, but throws an undefined-var
;; error the moment other Lisp code (e.g. a package) calls it as a
;; regular function from within another form.
(define editor-delete-next-char (lambda () (begin
                                            (move-cursor "right")
                                            (editor-delete-previous-char)
                                            )
                                  )
  )


(define (char-between ch lo hi)
  (if (char>=? ch lo)
      (char<=? ch hi)
      #f))

(define (alphanumericp ch)
  (if ch
      (if (char-between ch #\a #\z)
          #t
          (if (char-between ch #\A #\Z)
              #t
              (if (char-between ch #\0 #\9)
                  #t
                  #f)))
      #f))


(define (word-char-p ch)
  (if (alphanumericp ch)
      #t
      #f))

;; Move the cursor forward to just past the end of a word:
;;   - sitting on a word character  -> end of that word;
;;   - sitting on anything else     -> skip the non-word run (across line
;;     breaks) and stop at the end of the next word.
;; Both loops step one column at a time. (editor-read-char) is #f at end
;; of line and word-char-p is #f for #f, so each loop stops there; the
;; skip loop only crosses onto the next line while one exists, so this
;; still terminates at the very end of the buffer.

(define (editor--consume-word)
  (if (word-char-p (editor-read-char))
      (begin (move-cursor "right") (editor--consume-word))
      #f))

(define (editor--skip-to-word)
  (let ((ch (editor-read-char)))
    (if ch
        (if (word-char-p ch)
            #f
            (begin (move-cursor "right") (editor--skip-to-word)))
        ;; end of line — cross to the next one if there is one
        (if (< (cursor-row) (- (buffer-line-count) 1))
            (begin (move-cursor "right") (editor--skip-to-word))
            #f))))

(define editor-move-to-end-of-word
  (lambda ()
    (begin
      (editor--skip-to-word)
      (editor--consume-word))))

;; Do the same but backward: skip to the end of the word before the cursor,
;; then to its first character. Both step left and look at the character
;; reached; they stop at the start of the buffer, which has nothing before it.
(define (editor--skip-to-word-backward)
  (if (and (= (cursor-row) 0) (= (cursor-col) 0))
      #f
      (begin
        (move-cursor "left")
        (if (word-char-p (editor-read-char))
            #f
            (editor--skip-to-word-backward)))))

(define (editor--consume-word-backward)
  (if (= (cursor-col) 0)
      #f
      (begin
        (move-cursor "left")
        (if (word-char-p (editor-read-char))
            (editor--consume-word-backward)
            (move-cursor "right")))))

(define editor-move-to-begin-of-word
  (lambda ()
    (begin
      (editor--skip-to-word-backward)
      (editor--consume-word-backward))))

;; Types `line`'s leading spaces and tabs again, from its character `i` on.
(define (insert-indent-of line i)
  (if (and (< i (string-length line))
           (or (char=? (string-ref line i) #\space)
               (char=? (string-ref line i) #\tab)))
      (begin
        (editor-insert-char (substring line i (+ i 1)))
        (insert-indent-of line (+ i 1)))
      #f))

;; Auto-indent: match the indentation of the line the cursor is leaving.
(define enter-and-tab
  (lambda ()
    (let ((line (line-text (cursor-row))))
      (editor-insert-new-line)
      (insert-indent-of line 0))))

;; A live-filtering buffer switcher — same primitive CTRL-O's outline and
;; CTRL-P's file finder are each built on (editor-list-popup + #t), just
;; over (list-buffers) instead of a file's symbols or the project's file
;; list. Labels are the exact same "<id>: <filename>[ *]" text
;; editor-switch-buffer-popup (buffer_switcher.c) already draws, so this
;; looks identical to it — the only difference is being able to type to
;; narrow instead of only arrowing through every open buffer.
(define (editor-buffer-picker)
  (editor-list-popup "Buffers"
                      (list-buffers)
                      (lambda (id) (editor-switch-to-buffer id))
                      '()
                      #t))

;; HELP — CTRL-x h k: what a key runs. CTRL-x h b: every key binding.
;; CTRL-x h f: a function's definition and the keys bound to it.
(define (help--pad s width)
  (if (< (string-length s) width)
      (string-append s (make-string (- width (string-length s)) #\space))
      (string-append s " ")))

(define (help--show title lines)
  (let ((id (editor-scratch-open title)))
    (editor-scratch-set-lines id lines)
    (editor-scratch-set-prefix id "help-view")
    (editor-switch-to-buffer id)))

(define (describe-bindings)
  (help--show "*bindings*"
              (cons (string-append (help--pad "PREFIX" 12) (help--pad "KEY" 16) "COMMAND")
                    (map (lambda (b)
                           (string-append (help--pad (car b) 12)
                                          (help--pad (car (cdr b)) 16)
                                          (car (cdr (cdr b)))))
                         (key-bindings)))))

(define (describe-function-prompt)
  (let ((name (editor-prompt "Describe function: %u" "" #f)))
    (if (and name (> (string-length name) 0))
        (help--show "*help*" (describe-function name)))))

;; SETTINGS — CTRL-x c s lists every setting with its value, default and
;; what it does; M-x describe-variable-prompt describes one.
(define (settings--show title lines)
  (let ((id (editor-scratch-open title)))
    (editor-scratch-set-lines id lines)
    (editor-scratch-set-prefix id "settings-view")
    (editor-switch-to-buffer id)))

(define (list-settings)
  (settings--show "*settings*" (settings)))

(define (describe-variable-prompt)
  (let ((name (editor-prompt "Describe variable: %u" "" #f)))
    (if (and name (> (string-length name) 0))
        (settings--show "*help*" (describe-variable name)))))

;; Global
(map-key "CTRL-g" '(editor-set-prefix "no-prefix") "*")

;; no-prefix
(map-key "CTRL-x" '(editor-set-prefix "user") "no-prefix")
(map-key "ALT-x" execute-command "no-prefix")
(map-key "ARROW-UP" '(move-cursor "up") "no-prefix")
(map-key "ARROW-DOWN" '(move-cursor "down") "no-prefix")
(map-key "ARROW-RIGHT" '(move-cursor "right") "no-prefix")
(map-key "ARROW-LEFT" '(move-cursor "left") "no-prefix")
;; Alt/Option + Right — jump to the end of the next word. Recognised from
;; ESC[1;3C, ESC-ESC[C and ESC-f, so it works whether the terminal sends
;; Option+Right as a CSI-modifier arrow or (Terminal.app / iTerm default)
;; as readline's M-f.
(map-key "ALT-ARROW-RIGHT" editor-move-to-end-of-word "no-prefix")
(map-key "ALT-ARROW-LEFT" editor-move-to-begin-of-word "no-prefix")
(map-key "ENTER" enter-and-tab "no-prefix")
(map-key "CTRL-a" move-cursor-beg-line "no-prefix")
(map-key "CTRL-e" move-cursor-end-line "no-prefix")
(map-key "BACKSPACE" editor-delete-previous-char "no-prefix")
(map-key "DEL" editor-delete-next-char "no-prefix")
(map-key "PAGE-UP" move-cursor-page-up "no-prefix")
(map-key "PAGE-DOWN" move-cursor-page-down "no-prefix")
(map-key "TAB" editor-insert-tab "no-prefix")
(map-key "CTRL-s" buffer-find "no-prefix")
(map-key "CTRL-r" buffer-find-reverse "no-prefix")
(map-key "F3" buffer-find-word "no-prefix")
(map-key "F2" buffer-find-word-reverse "no-prefix")
;; Fuzzy project-file picker: type to narrow every file in the project
;; (git ls-files / find), ENTER opens the highlight. CTRL-p / CTRL-n also
;; move the selection while it's open.
;; The jump list: every LSP jump (definition, a reference, a symbol, a
;; diagnostic) remembers where it started. ALT-a goes back there, ALT-z
;; returns; also CTRL-x p o and CTRL-x p i. (jump-push) records a place by hand.
(map-key "ALT-a" jump-back "no-prefix")
(map-key "ALT-z" jump-forward "no-prefix")
(map-key "CTRL-p" find-file "no-prefix")
(map-key "CTRL-y" editor-paste "no-prefix")
(map-key "CTRL-k" editor-cut-end-line "no-prefix")
(map-key "CTRL-l" editor-copy-end-line "no-prefix")
(map-key "CTRL-SPACE" editor-set-mark "no-prefix")
(map-key "CTRL-DEL" editor-kill-region "no-prefix")
(map-key "CTRL-w" editor-cut-region "no-prefix")
(map-key "ALT-w" editor-copy-region "no-prefix")

;; user
(map-key "p" '(editor-set-prefix "project") "user")
(map-key "CTRL-c" editor-quit "user")
(map-key "CTRL-s" editor-save "user")
(map-key "f" editor-open-file "user")
(map-key "c" '(editor-set-prefix "config") "user")
(map-key "ARROW-RIGHT" editor-switch-next-buffer "user")
(map-key "ARROW-LEFT" editor-switch-prev-buffer "user")
(map-key "b" editor-buffer-picker "user")
(map-key "k" editor-kill-buffer "user")
(map-key "\"" editor-split-screen-vertical "user")
(map-key "%" editor-split-screen-horizontal "user")
(map-key "o" editor-switch-next-pane "user")
(map-key "*" editor-unify-panes "user")
(map-key "0" editor-close-pane "user")        ; close this pane
(map-key "1" editor-close-other-panes "user") ; keep only this pane
(map-key "a" editor-move-cursor-beg-buffer "user")
(map-key "z" editor-move-cursor-end-buffer "user")
(map-key "t" editor-open-terminal "user")
(map-key "w" editor-copy-region "user")
(map-key "u" editor-undo "user")
(map-key "U" editor-redo "user")
(map-key "s" project-search "user")        ; text, anywhere in the project (smart case)
(map-key "S" project-search-word "user")   ; the whole word under the cursor
(map-key "r" query-replace "user")          ; y/n per match, ! rest, q stop
(map-key "R" project-query-replace "user")  ; same over the project (A = all files)

;; Code folding, by indentation (so in every language, language server or
;; not): CTRL-x TAB collapses the block the cursor is in into its first line,
;; and opens it again from there. CTRL-x / opens a menu: c close, o open,
;; a close every block of the file, u open them all, t toggle. The cursor
;; moving onto a hidden line, a search for instance, opens the fold around
;; it; clicking right of a folded line opens it too.
(map-key "TAB" fold-toggle "user")
(map-key "/" '(editor-set-prefix "fold") "user")
(map-key "t" fold-toggle "fold")
(map-key "c" fold-close "fold")
(map-key "o" fold-open "fold")
(map-key "a" fold-all "fold")
(map-key "u" fold-open-all "fold")

;; Keyboard macros: CTRL-x ( starts recording, CTRL-x ) stops, CTRL-x x
;; replays. (macro-run 10) replays ten times.
(map-key "(" macro-start "user")
(map-key ")" macro-end "user")
(map-key "x" macro-run "user")
(map-key "h" '(editor-set-prefix "help") "user")
(map-key "B" '(editor-set-prefix "debug") "user")  ; B for bug
(if (app-debug?) (map-key "m" memory-inspector "user"))

;; debug — everything under CTRL-x B, and one letter each inside the
;; *debug* panel. No function keys: on a Mac the F-row is media keys
;; unless fn is held, and F11 is Show Desktop even then (bind them in
;; personal-config if your keyboard has them: (map-key "F5" debug-continue
;; "no-prefix")). The adapter for each language comes from its package
;; (dap-adapter), e.g. gdb -i dap for C. CTRL-x B c asks for the program to
;; run; for anything more, (debug-start '(("program" . "build/app") ("args"
;; "-v"))) passes the adapter's own launch arguments.
(map-key "c" debug-continue "debug")            ; start (asks for the program), or continue
(map-key "n" debug-next "debug")
(map-key "i" debug-step-in "debug")
(map-key "u" debug-step-out "debug")
(map-key "q" debug-stop "debug")
(map-key "p" debug-pause "debug")
(map-key "s" debug-start "debug")
(map-key "a" debug-attach "debug")              ; a running program, picked from a list
(map-key "b" debug-toggle-breakpoint "debug")
(map-key "k" debug-breakpoint-condition "debug") ; stop only when an expression is true
(map-key "h" debug-breakpoint-hit-count "debug") ; stop only from the Nth hit on
(map-key "L" debug-logpoint "debug")             ; log a message there instead of stopping
(map-key "E" debug-exception-breakpoints "debug") ; which exceptions stop the program
(map-key "l" debug-breakpoints "debug")          ; listed in *search*, ENTER jumps
(map-key "x" debug-clear-breakpoints "debug")
(map-key "e" debug-evaluate "debug")            ; an expression, in the selected frame
(map-key "w" debug-watch "debug")               ; shown in the panel at every stop
(map-key "W" debug-unwatch "debug")
(map-key "g" debug-command "debug")             ; a command for the debugger (gdb's own)
(map-key "d" debug-panel "debug")
(map-key "o" debug-output "debug")
;; debug-view (inside *debug* and *debug-output*)
(map-key "ENTER" debug-panel-select "debug-view") ; select a frame, open a variable
(map-key "ARROW-UP" '(move-cursor "up") "debug-view")
(map-key "ARROW-DOWN" '(move-cursor "down") "debug-view")
(map-key "PAGE-UP" move-cursor-page-up "debug-view")
(map-key "PAGE-DOWN" move-cursor-page-down "debug-view")
(map-key "c" debug-continue "debug-view")
(map-key "n" debug-next "debug-view")
(map-key "i" debug-step-in "debug-view")
(map-key "u" debug-step-out "debug-view")
(map-key "q" debug-stop "debug-view")
(map-key "p" debug-pause "debug-view")
(map-key "e" debug-evaluate "debug-view")
(map-key "w" debug-watch "debug-view")
(map-key "W" debug-unwatch "debug-view")           ; the watch under the cursor
(map-key "g" debug-command "debug-view")
(map-key "o" debug-output "debug-view")
(map-key "CTRL-x" '(editor-set-prefix "user") "debug-view")
(map-key "ALT-x" execute-command "debug-view")

;; help
(map-key "k" describe-key "help")
(map-key "b" describe-bindings "help")
(map-key "f" describe-function-prompt "help")
(map-key "l" debug-log "help")                ; everything narval logged since it started

;; debug-log (inside *debug-log*: follows new lines while the cursor is on
;; the last one; l shows less detail, debug -> info -> warn -> error)
(map-key "ARROW-UP" '(move-cursor "up") "debug-log")
(map-key "ARROW-DOWN" '(move-cursor "down") "debug-log")
(map-key "PAGE-UP" move-cursor-page-up "debug-log")
(map-key "PAGE-DOWN" move-cursor-page-down "debug-log")
(map-key "a" editor-move-cursor-beg-buffer "debug-log")
(map-key "z" editor-move-cursor-end-buffer "debug-log")  ; and follow again
(map-key "l" debug-log-level "debug-log")
(map-key "c" debug-log-clear "debug-log")
(map-key "q" editor-kill-buffer "debug-log")
(map-key "CTRL-x" '(editor-set-prefix "user") "debug-log")
(map-key "ALT-x" execute-command "debug-log")

;; help-view (inside *help* and *bindings*; q closes)
(map-key "ARROW-UP" '(move-cursor "up") "help-view")
(map-key "ARROW-DOWN" '(move-cursor "down") "help-view")
(map-key "PAGE-UP" move-cursor-page-up "help-view")
(map-key "PAGE-DOWN" move-cursor-page-down "help-view")
(map-key "q" editor-kill-buffer "help-view")
(map-key "CTRL-x" '(editor-set-prefix "user") "help-view")

;; settings-view (inside *settings*; q closes)
(map-key "ARROW-UP" '(move-cursor "up") "settings-view")
(map-key "ARROW-DOWN" '(move-cursor "down") "settings-view")
(map-key "q" editor-kill-buffer "settings-view")
(map-key "CTRL-x" '(editor-set-prefix "user") "settings-view")
(map-key "ALT-x" execute-command "settings-view")

;; config
(map-key "c" editor-open-config "config")
(map-key "p" '(dired-open (package-directory)) "config")
(map-key "m" '(editor-open-file-path (string-append (package-directory "personal-config") "/init.lisp")) "config")
(map-key "s" list-settings "config")
;; Reload init.lisp and every package without restarting: what the config
;; set up is forgotten first, so a line you took out stops having an
;; effect too. Open files, panes, terminals and language servers stay.
(map-key "r" config-reload "config")
;; Who calls the function at the cursor, as a tree: its callers indented
;; under it, theirs under them. Type to filter, ENTER jumps to the call.
(define (lsp-call-hierarchy)
  (let ((calls (lsp-incoming-calls 3)))
    (cond ((null? calls) (editor-message "No call hierarchy here"))
          ((null? (cdr calls)) (editor-message "Nothing calls it"))
          (else (editor-list-popup "Callers" calls
                                   (lambda (loc)
                                     (begin
                                       (lsp-goto-location loc)
                                       (editor-recenter)))
                                   '()
                                   #t)))))

;; project
(map-key "d" lsp-definition "project")
(map-key "o" jump-back "project")       ; back to where the last jump started (also ALT-a)
(map-key "i" jump-forward "project")    ; and forward again (also ALT-z)
(map-key "f" lsp-references "project")   ; listed in *search*, ENTER jumps
(map-key "e" lsp-diagnostics "project")  ; every error/warning of the open files
(map-key "w" lsp-workspace-symbols "project") ; a function/type by name, anywhere
(map-key "m" lsp-expand-macro "project")      ; what the macro under the cursor expands to
(map-key "l" lsp-struct-layout "project")     ; offsets, sizes, padding of the struct (again hides)
(map-key "c" lsp-call-hierarchy "project")    ; who calls this, and who calls them
(map-key "h" lsp-hover "project")
(map-key "s" lsp-signature-help "project")
(map-key "a" lsp-code-action "project")
(map-key "r" lsp-rename "project")
(map-key "z" lsp-format-buffer "project")
;; The project itself: switch to a remembered one (opens find-file in
;; it), trust it so its .narval/init.lisp loads, or open that file (a new
;; one starts with every setting as a commented-out placeholder).
;; n remembers any directory as a project, x forgets one (its files are
;; left alone), X forgets those whose directory is gone, u undoes t.
(map-key "p" project-switch "project")
(map-key "t" project-trust "project")
(map-key "u" project-untrust "project")
(map-key "c" project-open-config "project")
(map-key "n" project-add "project")
(map-key "x" project-remove "project")
(map-key "X" project-prune "project")
;; Starting a language server in a project is asked once and remembered;
;; L forgets the answers, so the next session asks again.
(map-key "L" project-lsp-forget "project")
;; The project's session (its open files, cursors and splits): S saves it
;; now, R reopens the saved one. (session-forget) deletes it.
(map-key "S" session-save "project")
(map-key "R" session-restore "project")

;; term
(map-key "ESCAPE" '(editor-set-prefix "no-prefix") "term")
(map-key "CTRL-x" '(editor-set-prefix "user") "term")

;; search
(map-key "ENTER" project-search-goto "search")
(map-key "ARROW-UP" '(move-cursor "up") "search")
(map-key "ARROW-DOWN" '(move-cursor "down") "search")
(map-key "PAGE-UP" move-cursor-page-up "search")
(map-key "PAGE-DOWN" move-cursor-page-down "search")
(map-key "CTRL-x" '(editor-set-prefix "user") "search")
;; The list opened by lsp-references and friends: back to where it was asked.
(map-key "ALT-a" jump-back "search")
(map-key "ALT-z" jump-forward "search")

;; memory (debug builds only — CTRL-x m to open; ENTER source, v sites/blocks,
;; s sort, b baseline, B clear it, r refresh, w export, CTRL-x to leave)
(if (app-debug?)
  (begin
    (map-key "ARROW-UP" '(move-cursor "up") "memory")
    (map-key "ARROW-DOWN" '(move-cursor "down") "memory")
    (map-key "PAGE-UP" move-cursor-page-up "memory")
    (map-key "PAGE-DOWN" move-cursor-page-down "memory")
    (map-key "r" memory-inspector-refresh "memory")
    (map-key "s" memory-inspector-sort "memory")
    (map-key "w" memory-inspector-export "memory")
    (map-key "v" memory-inspector-view "memory")
    (map-key "b" memory-inspector-baseline "memory")
    (map-key "B" memory-inspector-clear-baseline "memory")
    (map-key "ENTER" memory-inspector-goto "memory")
    (map-key "CTRL-x" '(editor-set-prefix "user") "memory")))

;; Your own modifications, kept out of this file so an update can replace it
;; without erasing them: ~/.narval/packages/personal-config/init.lisp,
;; created once by install.sh and never overwritten. Loaded last, so its
;; settings, colors and key bindings win over everything above, and every
;; function defined in this file is there to bind.
(add-package "personal-config")
