#!/bin/sh
# A copy of Xcode's lldb-dap that lldb may attach to, for debugging a program
# that reads the keyboard (or draws on the terminal) on macOS.
#
# Such a program runs in a terminal pane, *debuggee*, through the adapter's
# runInTerminal request: lldb-dap starts itself there as a launcher and lldb
# attaches to it. macOS refuses to attach to a program Apple signed, and the
# lldb-dap in Xcode is one: the session ends with "Timed out trying to get
# messages from the runInTerminal launcher". A copy signed on this Mac (an
# ad-hoc signature) can be attached to. It keeps using Xcode's LLDB.framework
# through links, so run this again after Xcode is updated.
#
#   tools/lldb-dap-copy.sh [folder]      (default ~/.narval/lldb-dap)
#
# then, in ~/.narval/packages/personal-config/init.lisp:
#   (dap-adapter "c2" "<folder>/Developer/usr/bin/lldb-dap" c--lldb-launch)
#   (define (debug-in-terminal)
#     (debug-start '(("adapter" . "c2") ("console" . "integratedTerminal")
#                    ("program" . "build/app"))))
# (or register it as "c" and "h" to replace the adapter the c package sets up).
set -e

[ "$(uname)" = Darwin ] || { echo "macOS only" >&2; exit 1; }
src=$(xcrun -f lldb-dap 2>/dev/null) || { echo "no lldb-dap: install Xcode" >&2; exit 1; }
dev=$(dirname "$(dirname "$(dirname "$src")")")      # .../Xcode.app/Contents/Developer
contents=$(dirname "$dev")                           # .../Xcode.app/Contents
[ -d "$contents/SharedFrameworks/LLDB.framework" ] || {
  echo "needs Xcode.app (its SharedFrameworks hold LLDB.framework); found lldb-dap at $src" >&2
  exit 1
}
dest=${1:-$HOME/.narval/lldb-dap}

mkdir -p "$dest/Developer/usr/bin" "$dest/Developer/System/Library"
ln -sfn "$contents/SharedFrameworks" "$dest/SharedFrameworks"
ln -sfn "$dev/Library" "$dest/Developer/Library"
ln -sfn "$dev/System/Library/PrivateFrameworks" "$dest/Developer/System/Library/PrivateFrameworks"
cp "$src" "$dest/Developer/usr/bin/lldb-dap"
codesign --force -s - "$dest/Developer/usr/bin/lldb-dap" 2>/dev/null
echo "$dest/Developer/usr/bin/lldb-dap"
