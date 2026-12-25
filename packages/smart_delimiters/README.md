# Smart delimiters

Smart delimiters is a package for narval editor. The aim of it is to add closure delimiter when opening it.

## Install
Clone this repo in the packages folder of narval (`~/.narval/packages`).
``` bash
git clone https://homelinuxserver.ddns.net/git/arthur/smart_delimiters.git ~/.narval/packages/smart_delimiters
```
Then add the following line to your init file.

``` lisp
(add-package "smart_delimiters")
```

## Functions

| Function | Description |
|:---------|:------------|
| `open-parenthesis` | insert open and close parenthensis then put the cursor in between |
| `open-brackets` | insert open and close brackets then put the cursor in between |
| `open-curly-brackets` | insert open and close curly brackets then put the cursor in between |
| `close-parenthesis`, `close-brackets`, `close-curly-brackets`, `close-chevrons` | step over the closing character when it is already under the cursor, so typing `)` after `(` gives `()`, not `())`; otherwise type it |
| `open-single-quotes` | insert two single quotes then put the cursor in between (see Quotes) |
| `open-double-quotes` | insert two double quotes then put the cursor in between (see Quotes) |

## Quotes

A quote key types a single quote after an escaping `\`, and steps over the same quote when it is already under the cursor. `'` also types a single quote after a letter, a digit or `_`, so `it's` stays as typed. Elsewhere the key inserts the pair.

## Binding

All functions are binded to the corresponding key. The closing keys (`)`, `]`, `}`, `>`) only change what the key does when the same character is next to the cursor.

