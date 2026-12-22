;; ─── Compile ────────────────────────────────────────────────────────────────
;; (add-package "compile") — runs a build, a test run or any command from the
;; project's root and turns what it prints into places to jump to. Any language:
;; gcc, clang, rustc, go, node, eslint, python, php, perl, MSVC, tsc, make, ninja...
;;
;; The output is live in a read-only *compilation* pane cut off below the
;; file you are in, without taking the focus. Errors are red, warnings
;; amber, notes dim. The last line says how it went: exit code, error and
;; warning counts, time. One command runs at a time; starting another
;; replaces it.
;;
;; Keys (prefix CTRL-x C):
;;
;;   CTRL-x C c   compile: asks for the command, filled in with this
;;                project's last one, else its compile-command, else the first
;;                task found
;;   CTRL-x C r   recompile: the same command again
;;   CTRL-x C t   task: pick from the project's tasks (make targets, cargo,
;;                go, npm scripts, meson, cmake, pytest, or compile-tasks)
;;   CTRL-x C k   kill the running command
;;   CTRL-x C b   go to the *compilation* buffer
;;   CTRL-x C n / p   next / previous error
;;   CTRL-x n / N     the same, shorter
;;
;; Next/previous work from any buffer, wrap around, and skip notes unless
;; there is nothing else; the message shows in the status line.
;;
;; In *compilation* (keys of its own, sticky):
;;
;;   ENTER        open the file at the line and column, focus moves there
;;   n / p        next / previous error, focus stays here
;;   g            recompile            k   kill        t   tasks
;;   q            close the pane       a / z   top / bottom (z follows again)
;;   arrows, PAGE-UP, PAGE-DOWN, CTRL-x, ALT-x as everywhere
;;
;; The pane follows the output while the cursor is on its last row; move up
;; to read, and it stays where you are.
;;
;; PER PROJECT. Each setting is read with project-setting, so a project's own
;; .narval/init.lisp (once trusted: CTRL-x p t) can change it for that
;; project alone:
;;
;;   (define compile-command "make -j8")     ; what CTRL-x C c offers first
;;   (define compile-directory "build")      ; where it runs, from the project root
;;   (define compile-tasks                   ; the task list, (key label command),
;;     '(("b" "Build"  "make -j8")           ; the shape of dashboard-commands
;;       ("t" "Test"   "make test")          ; (which it falls back to)
;;       ("f" "Flash"  "make flash")))
;;   (define compile-save-first #f)          ; don't save modified files first
;;
;; Without compile-tasks the tasks are found from the project's files: meson,
;; cmake, make (its targets), cargo, go, package.json scripts, pytest.
;;
;; HOOK. (add-hook "compilation-finished" (lambda (command exit errors warnings) ...))
;; runs when a command has ended (exit is -1 when it was killed).

(define compile-command #f)
(define compile-directory #f)
(define compile-tasks #f)
(define compile-save-first #t)

;; Each project's last command: ((root . command) ...)
(define compile--history '())

(define (compile--setting name) (project-setting name))

;; ─── small helpers ──────────────────────────────────────────────────────────

(define (compile--join a b) (string-append a "/" b))

(define (compile--exists? path) (if (file-attributes path) #t #f))

(define (compile--has? root name) (compile--exists? (compile--join root name)))

(define (compile--pad s width)
  (if (< (string-length s) width)
      (compile--pad (string-append s " ") width)
      s))

(define (compile--lines path)
  (let ((text (read-file path 400000)))
    (if (and text (not (string=? text "")))
        (string-split text "\n")
        '())))

(define (compile--take lst n)
  (if (or (null? lst) (<= n 0))
      '()
      (cons (car lst) (compile--take (cdr lst) (- n 1)))))

(define (compile--member-string? s lst)
  (cond ((null? lst) #f)
        ((string=? s (car lst)) #t)
        (else (compile--member-string? s (cdr lst)))))

;; ─── finding the tasks ──────────────────────────────────────────────────────
;; A task is (key label command), as in dashboard-commands.

(define (compile--task-key t) (car t))
(define (compile--task-label t) (car (cdr t)))
(define (compile--task-command t) (car (cdr (cdr t))))

(define (compile--task? t)
  (and (pair? t) (pair? (cdr t)) (pair? (cdr (cdr t)))
       (string? (car (cdr t))) (string? (car (cdr (cdr t))))))

;; make: the targets of the Makefile, in the order it lists them. A rule is
;; a line that starts in column 0 with a plain name and a colon (not :=).
(define (compile--target-char? c)
  (let ((n (char->integer c)))
    (or (char-alphabetic? c) (char-numeric? c)
        (= n 95) (= n 45) (= n 46) (= n 47))))

(define (compile--scan-target line i n)
  (cond ((>= i n) #f)
        ((= (char->integer (string-ref line i)) 58)
         (if (or (= i 0)
                 (and (< (+ i 1) n) (= (char->integer (string-ref line (+ i 1))) 61)))
             #f
             (substring line 0 i)))
        ((compile--target-char? (string-ref line i)) (compile--scan-target line (+ i 1) n))
        (else #f)))

(define (compile--target-of line)
  (let ((n (string-length line)))
    (if (or (= n 0) (> n 200))
        #f
        (let ((c (string-ref line 0)))
          (if (or (char-alphabetic? c) (char-numeric? c) (= (char->integer c) 95))
              (compile--scan-target line 0 n)
              #f)))))

(define (compile--collect-targets lines seen)
  (if (null? lines)
      '()
      (let ((t (compile--target-of (car lines))))
        (if (and t (not (compile--member-string? t seen)))
            (cons t (compile--collect-targets (cdr lines) (cons t seen)))
            (compile--collect-targets (cdr lines) seen)))))

(define (compile--makefile root)
  (cond ((compile--has? root "Makefile") "Makefile")
        ((compile--has? root "GNUmakefile") "GNUmakefile")
        ((compile--has? root "makefile") "makefile")
        (else #f)))

(define (compile--make-tasks root)
  (let ((file (compile--makefile root)))
    (if (not file)
        '()
        (let ((targets (compile--take
                        (filter (lambda (t) (not (string=? t "all")))
                                (compile--collect-targets (compile--lines (compile--join root file)) '()))
                        25)))
          (cons (list "m" "make" "make")
                (map (lambda (t) (list "" (string-append "make " t) (string-append "make " t)))
                     targets))))))

;; package.json: the keys of its "scripts" object, found line by line (the
;; way npm writes it).
(define (compile--quoted line)
  ;; the first "quoted" word of a line, or #f
  (let ((n (string-length line)))
    (compile--quoted-from line 0 n)))

(define (compile--quote? line i) (= (char->integer (string-ref line i)) 34))

(define (compile--quoted-from line i n)
  (cond ((>= i n) #f)
        ((compile--quote? line i) (compile--quoted-end line (+ i 1) (+ i 1) n))
        (else (compile--quoted-from line (+ i 1) n))))

(define (compile--quoted-end line start i n)
  (cond ((>= i n) #f)
        ((compile--quote? line i) (substring line start i))
        (else (compile--quoted-end line start (+ i 1) n))))

(define (compile--contains-char? line code)
  (compile--contains-from line code 0 (string-length line)))

(define (compile--contains-from line code i n)
  (cond ((>= i n) #f)
        ((= (char->integer (string-ref line i)) code) #t)
        (else (compile--contains-from line code (+ i 1) n))))

(define (compile--first-code line i n)
  ;; the code of the first character that is not a space or tab, or 0
  (cond ((>= i n) 0)
        ((or (= (char->integer (string-ref line i)) 32)
             (= (char->integer (string-ref line i)) 9))
         (compile--first-code line (+ i 1) n))
        (else (char->integer (string-ref line i)))))

(define (compile--closes? line)
  (= (compile--first-code line 0 (string-length line)) 125))

;; The scripts object ends at the line that starts with a closing brace. A
;; brace inside a script ("src/**/*.{js,ts}", "${HOME}") is part of it. A
;; "scripts": {} (or one that closes on its own line) has no keys.
(define (compile--script-keys lines in-scripts)
  (cond ((null? lines) '())
        ((not in-scripts)
         (let ((q (compile--quoted (car lines))))
           (compile--script-keys (cdr lines)
                                 (and q (string=? q "scripts")
                                      (compile--contains-char? (car lines) 123)
                                      (not (compile--contains-char? (car lines) 125))))))
        ((compile--closes? (car lines)) '())
        (else
         (let ((q (if (> (string-length (car lines)) 300) #f (compile--quoted (car lines)))))
           (if q
               (cons q (compile--script-keys (cdr lines) #t))
               (compile--script-keys (cdr lines) #t))))))

(define (compile--npm-runner root)
  (cond ((compile--has? root "pnpm-lock.yaml") "pnpm")
        ((compile--has? root "yarn.lock") "yarn")
        ((or (compile--has? root "bun.lockb") (compile--has? root "bun.lock")) "bun")
        (else "npm")))

(define (compile--npm-tasks root)
  (if (not (compile--has? root "package.json"))
      '()
      (let ((runner (compile--npm-runner root))
            (keys (compile--take (compile--script-keys
                                  (compile--lines (compile--join root "package.json")) #f)
                                 25)))
        (map (lambda (k)
               (list "" (string-append runner " run " k)
                     (cond ((string=? k "test") (string-append runner " test"))
                           ((string=? k "start") (string-append runner " start"))
                           (else (string-append runner " run " k)))))
             keys))))

(define (compile--meson-tasks root)
  (if (not (compile--has? root "meson.build"))
      '()
      (if (compile--has? root "build/build.ninja")
          '(("b" "Build" "meson compile -C build")
            ("t" "Test" "meson test -C build --print-errorlogs")
            ("c" "Reconfigure" "meson setup --reconfigure build"))
          '(("b" "Configure" "meson setup build")
            ("t" "Test" "meson test -C build --print-errorlogs")))))

(define (compile--cmake-tasks root)
  (if (not (compile--has? root "CMakeLists.txt"))
      '()
      (if (compile--has? root "build/CMakeCache.txt")
          '(("b" "Build" "cmake --build build")
            ("t" "Test" "ctest --test-dir build --output-on-failure"))
          '(("b" "Configure" "cmake -S . -B build")
            ("t" "Test" "ctest --test-dir build --output-on-failure")))))

(define (compile--cargo-tasks root)
  (if (compile--has? root "Cargo.toml")
      '(("b" "Build" "cargo build")
        ("c" "Check" "cargo check")
        ("t" "Test" "cargo test")
        ("r" "Run" "cargo run")
        ("l" "Clippy" "cargo clippy"))
      '()))

(define (compile--go-tasks root)
  (if (compile--has? root "go.mod")
      '(("b" "Build" "go build ./...")
        ("t" "Test" "go test ./...")
        ("v" "Vet" "go vet ./...")
        ("r" "Run" "go run ."))
      '()))

;; python3 where there is one (macOS and most Linux have no plain "python").
(define (compile--python)
  (cond ((string=? (system-type) "windows") "python")
        ((find-program "python3") "python3")
        (else "python")))

(define (compile--python-tasks root)
  (if (or (compile--has? root "pytest.ini") (compile--has? root "tox.ini")
          (compile--has? root "conftest.py") (compile--has? root "pyproject.toml")
          (compile--has? root "setup.py") (compile--has? root "setup.cfg"))
      (list (list "t" "Test" (string-append (compile--python) " -m pytest")))
      '()))

(define (compile--dedupe tasks seen)
  (cond ((null? tasks) '())
        ((compile--member-string? (compile--task-command (car tasks)) seen)
         (compile--dedupe (cdr tasks) seen))
        (else (cons (car tasks)
                    (compile--dedupe (cdr tasks)
                                     (cons (compile--task-command (car tasks)) seen))))))

(define (compile--detect-tasks root)
  (if (string=? root "")
      '()
      (compile--dedupe
       (append (compile--meson-tasks root)
               (compile--cmake-tasks root)
               (compile--make-tasks root)
               (compile--cargo-tasks root)
               (compile--go-tasks root)
               (compile--npm-tasks root)
               (compile--python-tasks root))
       '())))

;; The project's tasks: compile-tasks, else dashboard-commands (the same
;; shape), else what its files say.
(define (compile--tasks root)
  (let ((own (compile--setting "compile-tasks"))
        (dash (compile--setting "dashboard-commands")))
    (cond ((and (pair? own) (pair? (filter compile--task? own))) (filter compile--task? own))
          ((and (pair? dash) (pair? (filter compile--task? dash))) (filter compile--task? dash))
          (else (compile--detect-tasks root)))))

;; ─── commands ───────────────────────────────────────────────────────────────

(define (compile--last root)
  (let ((entry (assoc root compile--history)))
    (if entry (cdr entry) #f)))

(define (compile--remember root command)
  (set! compile--history
        (cons (cons root command)
              (filter (lambda (e) (not (string=? (car e) root))) compile--history))))

(define (compile--default root)
  (let ((last (compile--last root))
        (own (compile--setting "compile-command"))
        (tasks (compile--tasks root)))
    (cond (last last)
          ((and (string? own) (not (string=? own ""))) own)
          ((pair? tasks) (compile--task-command (car tasks)))
          (else ""))))

(define (compile--run command)
  (let* ((root (project-root))
         (dir (compile--setting "compile-directory"))
         (save-root (if (string=? root "") (editor-pwd) root)))
    (compile--remember root command)
    (if (compile--setting "compile-save-first")
        (compile-save-buffers save-root))
    (if (and (string? dir) (not (string=? dir "")))
        (compile-run command dir)
        (compile-run command))))

;; CTRL-x C c: asks, with this project's last command filled in.
(define (compile)
  (let ((command (editor-prompt "Compile: %u (ESC to cancel)" (compile--default (project-root)) #f)))
    (if command (compile--run command))))

;; CTRL-x C r: the last command again.
(define (recompile)
  (let ((last (compile--last (project-root))))
    (if last
        (compile--run last)
        (compile))))

;; CTRL-x C t: a list of the project's tasks.
(define (compile-task)
  (let ((tasks (compile--tasks (project-root))))
    (if (null? tasks)
        (editor-message "No tasks found: define compile-tasks in .narval/init.lisp")
        (editor-list-popup "Tasks"
                           (map (lambda (t)
                                  (cons (string-append (compile--pad (compile--task-label t) 22)
                                                       (compile--task-command t))
                                        (compile--task-command t)))
                                tasks)
                           (lambda (command) (compile--run command))
                           '()
                           #t))))

(define (kill-compilation) (compile-kill))
(define (next-error) (compile-next-error))
(define (previous-error) (compile-previous-error))

;; ─── keys ───────────────────────────────────────────────────────────────────

(add-prefix "compile")
(map-key "C" '(editor-set-prefix "compile") "user")
(map-key "c" compile "compile")
(map-key "r" recompile "compile")
(map-key "t" compile-task "compile")
(map-key "k" kill-compilation "compile")
(map-key "b" compile-show-buffer "compile")
(map-key "n" next-error "compile")
(map-key "p" previous-error "compile")
(map-key "n" next-error "user")
(map-key "N" previous-error "user")

;; Inside *compilation*.
(add-prefix "compilation" #t)
(map-key "ENTER" compile-goto-error "compilation")
(map-key "n" compile-next-error "compilation")
(map-key "p" compile-previous-error "compilation")
(map-key "g" recompile "compilation")
(map-key "k" kill-compilation "compilation")
(map-key "t" compile-task "compilation")
(map-key "q" compile-close "compilation")
(map-key "ARROW-UP" '(move-cursor "up") "compilation")
(map-key "ARROW-DOWN" '(move-cursor "down") "compilation")
(map-key "ARROW-LEFT" '(move-cursor "left") "compilation")
(map-key "ARROW-RIGHT" '(move-cursor "right") "compilation")
(map-key "PAGE-UP" move-cursor-page-up "compilation")
(map-key "PAGE-DOWN" move-cursor-page-down "compilation")
(map-key "a" editor-move-cursor-beg-buffer "compilation")
(map-key "z" editor-move-cursor-end-buffer "compilation")
(map-key "CTRL-x" '(editor-set-prefix "user") "compilation")
(map-key "ALT-x" execute-command "compilation")
