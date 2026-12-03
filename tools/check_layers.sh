#!/bin/sh
# Checks the layering of narval's libraries (see docs/SPLIT-PLAN.md):
#
#     narval (the editor)          anything
#       narval-term, narval-lisp   only their own layer and the ones below
#       narval-base                only its own layer, os.h and the C library
#       narval-os                  src/os/, checked by check_os_boundary.sh
#
# A layer is a folder of src/ (base, lisp, term): its files may include the
# headers of that folder and of the ones below it (os, base), no others.
# For every file of a library layer it reports
#   * an #include "x/y.h" of a header that is not in those folders, and
#   * a use of the global editor state `E` (the library would then depend
#     on the whole editor).
#
# Usage: tools/check_layers.sh [source-root] [--strict]
#   default   report mode: prints the violations and exits 0
#   --strict  exits 1 if there is any violation (what the `layers` test runs)
#
# That the libraries also link by themselves is checked by the link-base,
# link-lisp and link-term tests (meson.build, test/layer_link.c).

strict=0
root=
for a in "$@"; do
  case "$a" in
    --strict) strict=1 ;;
    *) root="$a" ;;
  esac
done
root="${root:-$(dirname "$0")/..}"
cd "$root" || exit 2

out=$(mktemp) || exit 2
trap 'rm -f "$out"' EXIT

# ─── The layers ───────────────────────────────────────────────────────────────
# The lists are the folders' contents: a new file is checked by being put
# in its layer's folder.

headers_of() { for d in "$@"; do ls src/"$d"/*.h 2>/dev/null; done | sed 's#.*/##' | sort -u | tr '\n' ' '; }
files_of() {
  find src/"$1" \( -name '*.c' -o -name '*.h' \) | sort | grep . ||
    { echo "check_layers.sh: no files in src/$1" >&2; exit 2; }
}
BASE_HDRS=$(headers_of os base)
LISP_HDRS=$(headers_of os base lisp)
TERM_HDRS=$(headers_of os base term)

# ─── The check ────────────────────────────────────────────────────────────────

check_layer() {
  name=$1; files=$2; allowed=$3
  for f in $files; do
    [ -f "$f" ] || continue
    # An #include of a header the layer may not use.
    sed -n 's/^[[:space:]]*#[[:space:]]*include[[:space:]]*"\([^"]*\)".*/\1/p' "$f" |
    while IFS= read -r inc; do
      h=${inc##*/}
      case " $allowed " in
        *" $h "*) ;;
        *) echo "$name: $f includes $h" >> "$out" ;;
      esac
    done
    # A use of the global editor state, outside comments.
    grep -nE '(^|[^A-Za-z0-9_])E\.[A-Za-z_]|extern[[:space:]]+EditorConfig[[:space:]]+E' "$f" |
    grep -vE '^[0-9]+:[[:space:]]*(//|/\*|\*)' |
    sed -n '1p' |
    while IFS= read -r l; do
      echo "$name: $f uses the editor state E (first at line ${l%%:*})" >> "$out"
    done
  done
}

check_layer base "$(files_of base)" "$BASE_HDRS"
check_layer lisp "$(files_of lisp)" "$LISP_HDRS"
check_layer term "$(files_of term)" "$TERM_HDRS"

n=$(wc -l < "$out" | tr -d ' ')
if [ "$n" -eq 0 ]; then
  echo "layers OK: base, lisp and term include nothing above them and use no E"
  exit 0
fi

echo "Layer violations ($n):"
sort "$out" | sed 's/^/  /'
if [ "$strict" -eq 1 ]; then
  exit 1
fi
echo "(report mode: tools/check_layers.sh --strict fails on these.)"
exit 0
