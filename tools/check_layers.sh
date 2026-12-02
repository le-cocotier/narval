#!/bin/sh
# Checks the layering of narval's libraries (see docs/SPLIT-PLAN.md):
#
#     narval (the editor)          anything
#       narval-term, narval-lisp   only their own layer and the ones below
#       narval-base                only its own layer, os.h and the C library
#       narval-os                  src/os/, checked by check_os_boundary.sh
#
# For every file of a library layer it reports
#   * an #include "x.h" of a header that is not in the layer's list, and
#   * a use of the global editor state `E` (the library would then depend
#     on the whole editor).
#
# A file or header named here that does not exist (yet) is skipped, so the
# lists can name the target layout before every file has moved there.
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
# Headers each layer may include, besides itself. The lists are cumulative:
# a layer may include everything the layers below it may.

OS_HDRS="os.h"

BASE_FILES="src/gutils.c src/utils.c src/append_buffer.c src/cJSON.c src/jsonrpc_stream.c
  src/subprocess.c src/project_files.c src/utf8.c src/debug_log.c src/text_rows.c
  include/galloc.h include/utils.h include/append_buffer.h include/cJSON.h
  include/jsonrpc_stream.h include/subprocess.h include/project_files.h
  include/utf8.h include/debug_log.h include/text_types.h include/text_rows.h"
BASE_HDRS="$OS_HDRS galloc.h utils.h append_buffer.h cJSON.h jsonrpc_stream.h subprocess.h
  project_files.h utf8.h debug_log.h text_types.h text_rows.h define.h"

LISP_FILES="src/lisp_impl.c include/lisp.h include/lisp_lib.h"
LISP_HDRS="$BASE_HDRS lisp.h lisp_lib.h"

TERM_FILES="src/ansi_parser.c src/term_render.c src/screen_diff.c src/screen_driver.c
  include/ansi_parser.h include/term_render.h include/screen_diff.h include/screen_driver.h
  include/term_types.h"
TERM_HDRS="$BASE_HDRS term_types.h ansi_parser.h term_render.h screen_diff.h screen_driver.h"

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

# Normalise the lists (newlines to spaces) before they are used as patterns.
BASE_HDRS=$(echo $BASE_HDRS); LISP_HDRS=$(echo $LISP_HDRS); TERM_HDRS=$(echo $TERM_HDRS)

check_layer base "$BASE_FILES" "$BASE_HDRS"
check_layer lisp "$LISP_FILES" "$LISP_HDRS"
check_layer term "$TERM_FILES" "$TERM_HDRS"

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
