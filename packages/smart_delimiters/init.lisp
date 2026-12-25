
(define open-parenthesis (lambda() (begin
                                   (editor-insert-char "(")
                                   (editor-insert-char ")")
                                   (move-cursor "left")
                                   )
                           )
  )

(define open-brackets (lambda() (begin
                                   (editor-insert-char "[")
                                   (editor-insert-char "]")
                                   (move-cursor "left")
                                   )
                           )
  )

(define open-curly-brackets (lambda() (begin
                                   (editor-insert-char "{")
                                   (editor-insert-char "}")
                                   (move-cursor "left")
                                   )
                           )
  )

(define open-chevrons (lambda() (begin
                                   (editor-insert-char "<")
                                   (editor-insert-char ">")
                                   (move-cursor "left")
                                   )
                           )
  )

;; QUOTES
;; A quote opens and closes with the same key, so what the key does depends
;; on what is around the cursor.

;; The character at column `col` of the cursor's line, "" when there is none.
(define (smart-delimiters--char-at col)
  (if (or (< col 0) (>= (cursor-row) (buffer-line-count)))
      ""
      (buffer-text (cursor-row) col (cursor-row) (+ col 1))))

;; A letter, a digit or "_". Anything longer than one byte is taken for a
;; letter outside ASCII, as in "été".
(define (smart-delimiters--word? c)
  (cond ((= (string-length c) 0) #f)
        ((> (string-length c) 1) #t)
        (else (or (char-alphanumeric? (string-ref c 0))
                  (char=? (string-ref c 0) #\_)))))

;; Whether what is typed at column `col` is escaped: an odd number of "\"
;; comes before it.
(define (smart-delimiters--escaped? col)
  (and (string=? (smart-delimiters--char-at (- col 1)) "\\")
       (not (smart-delimiters--escaped? (- col 1)))))

;; Escaped: the quote alone. Before the same quote: step over it. A "'"
;; after a word (the apostrophe of "it's"): the quote alone. Elsewhere,
;; '"' after a word included (f"...", L"..."): the pair.
(define (smart-delimiters--quote q)
  (cond ((smart-delimiters--escaped? (cursor-col))
         (editor-insert-char q))
        ((string=? (smart-delimiters--char-at (cursor-col)) q)
         (move-cursor "right"))
        ((and (string=? q "'")
              (smart-delimiters--word? (smart-delimiters--char-at (- (cursor-col) 1))))
         (editor-insert-char q))
        (else (begin
                (editor-insert-char q)
                (editor-insert-char q)
                (move-cursor "left")))))

(define open-single-quotes (lambda () (smart-delimiters--quote "'")))

(define open-double-quotes (lambda () (smart-delimiters--quote "\"")))

;; CLOSING CHARACTERS
;; Opening a delimiter already typed its closing one, so typing the closing
;; one steps over it instead of adding a second. With another character
;; (or the end of the line) after the cursor it is typed as it is.
(define (smart-delimiters--close c)
  (if (string=? (smart-delimiters--char-at (cursor-col)) c)
      (move-cursor "right")
      (editor-insert-char c)))

(define close-parenthesis (lambda () (smart-delimiters--close ")")))
(define close-brackets (lambda () (smart-delimiters--close "]")))
(define close-curly-brackets (lambda () (smart-delimiters--close "}")))
(define close-chevrons (lambda () (smart-delimiters--close ">")))


(map-key "(" open-parenthesis "no-prefix")
(map-key "[" open-brackets "no-prefix")
(map-key "{" open-curly-brackets "no-prefix")
(map-key "'" open-single-quotes "no-prefix")
(map-key "\"" open-double-quotes "no-prefix")
(map-key "<" open-chevrons "no-prefix")
(map-key ")" close-parenthesis "no-prefix")
(map-key "]" close-brackets "no-prefix")
(map-key "}" close-curly-brackets "no-prefix")
(map-key ">" close-chevrons "no-prefix")
