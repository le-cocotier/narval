#!/bin/sh
# Files open in colour on a fresh install, without a question about a
# language server and without a key bound that the user didn't ask for:
# the default config loads the "syntax" package, which holds colours only,
# and none of the language packages (they come with a server and keys).
#
# Usage: test/test_default_syntax.sh <narval binary> <source root>

narval="$1"
root="$2"
[ -x "$narval" ] && [ -f "$root/config/init.lisp" ] || { echo "usage: $0 <narval> <source root>" >&2; exit 2; }

tmp=$(mktemp -d) || exit 2
trap 'rm -rf "$tmp"' EXIT
failures=0
fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
pass() { echo "ok: $*"; }

# The package itself: colours, nothing that prompts or binds.
syntax="$root/packages/syntax/init.lisp"
[ -f "$syntax" ] || fail "no packages/syntax/init.lisp"
if grep -nE '\((lsp-server|lsp-server-install|dap-adapter|map-key|add-hook|add-prefix|unmap-key)[ )]' "$syntax" >"$tmp/forbidden"; then
  cat "$tmp/forbidden"
  fail "the syntax package must not register a server, a debugger, a hook or a key"
else
  pass "the syntax package is colours only"
fi
grep -q '^(syntax--c "c")' "$syntax" 2>/dev/null &&
  pass "it colours C" || fail "no C in the syntax package"

# The default config enables it, and the language packages stay off.
grep -q '^(add-package "syntax")' "$root/config/init.lisp" &&
  pass "config/init.lisp enables syntax" || fail "config/init.lisp does not enable syntax"
if grep -nE '^\(add-package "(c|python|rust|php|latex|yaml|nodejs|angular|lisp|markdown|stm32)"\)' "$root/config/init.lisp" >"$tmp/langs"; then
  cat "$tmp/langs"
  fail "a language package is on by default (it would ask about its server and bind keys)"
else
  pass "no language package is on by default"
fi

# A language package loads it too, so its files stay coloured.
for p in c python rust php latex yaml nodejs lisp markdown; do
  grep -q '("syntax")' "$root/packages/$p/package.lisp" || fail "$p does not require syntax"
done
pass "language packages require syntax"

# Started for real on a fresh HOME: syntax is loaded, c is not.
run() { HOME="$tmp/home" NARVAL_HOME= BELUGA_HOME= BELUGA_DATA_DIR= NARVAL_DATA_DIR="$root" "$narval" --sync-packages >"$tmp/out" 2>&1; }
mkdir -p "$tmp/home"
run || { cat "$tmp/out"; fail "first start exits with an error"; }
b="$tmp/home/.narval"
cat > "$b/packages/personal-config/init.lisp" <<LISP
(write-data-file "$tmp/probe" (list (package-loaded? "syntax") (package-loaded? "c")))
LISP
run || { cat "$tmp/out"; fail "start exits with an error"; }
if [ -f "$tmp/probe" ]; then
  [ "$(tr -d '\n ' <"$tmp/probe" | sed 's/^;.*//')" = "#t#f" ] &&
    pass "by default syntax is loaded and the c package is not" ||
    { cat "$tmp/probe"; fail "default packages"; }
else
  cat "$tmp/out"; fail "personal-config didn't run"
fi

# Adding a language package brings syntax along.
rm -f "$tmp/probe"
cat > "$b/packages/personal-config/init.lisp" <<LISP
(add-package "c")
(write-data-file "$tmp/probe" (list (package-loaded? "syntax") (package-loaded? "c")))
LISP
run || { cat "$tmp/out"; fail "start with c exits with an error"; }
[ "$(tr -d '\n ' <"$tmp/probe" | sed 's/^;.*//')" = "#t#t" ] &&
  pass "(add-package \"c\") still works" || fail "c package"

exit $((failures > 0))
