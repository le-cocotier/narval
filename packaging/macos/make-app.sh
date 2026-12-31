#!/bin/sh
# Builds Narval.app around a narval-gui binary, for /Applications (where
# Spotlight, Launchpad and the Dock find it) or anywhere else.
#
# Usage: packaging/macos/make-app.sh BUILD/narval-gui DEST/Narval.app [VERSION]
#
# The app holds the binary, the icon and Info.plist. It uses the libraries
# the binary was linked with (install.sh: Homebrew's SDL3 and SDL3_ttf), and
# ~/.narval for its config, packages and fonts, like the terminal narval.
#
# APP_DATA=<a meson install's share/narval> makes an app to hand to someone
# else (packaging/macos/build-packages.sh): the default config, packages and
# assets go in its Resources, so it needs no narval installed beside it.
set -eu

bin="$1"
app="$2"
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
version="${3:-$("$bin" --version 2>/dev/null | sed 's/^Narval //' || echo 0)}"

[ -x "$bin" ] || { echo "make-app.sh: $bin isn't an executable" >&2; exit 1; }

# Built next to the destination, then swapped in: a running Narval keeps
# working until it quits.
tmp="$app.new"
rm -rf "$tmp"
mkdir -p "$tmp/Contents/MacOS" "$tmp/Contents/Resources"
cp "$bin" "$tmp/Contents/MacOS/narval-gui"
cp "$root/assets/icons/narval.icns" "$tmp/Contents/Resources/narval.icns"
if [ -n "${APP_DATA:-}" ]; then
    cp -R "$APP_DATA/config" "$APP_DATA/packages" "$APP_DATA/assets" "$tmp/Contents/Resources/"
fi
sed "s/@VERSION@/$version/g" "$here/Info.plist" > "$tmp/Contents/Info.plist"
printf 'APPL????' > "$tmp/Contents/PkgInfo"
# Signed for this machine only (ad hoc): Apple Silicon runs nothing
# unsigned, and copying the binary dropped the linker's signature.
if [ -n "${APP_DATA:-}" ]; then
    # A release: a bad signature must stop the build.
    codesign --force --deep --sign - "$tmp"
    codesign --verify --deep --strict "$tmp"
elif command -v codesign >/dev/null 2>&1; then
    codesign --force --deep --sign - "$tmp" >/dev/null 2>&1 || true
fi
rm -rf "$app"
mv "$tmp" "$app"
# Tell Launch Services (Spotlight, Open With) about it now rather than on
# its next scan.
lsregister=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
# Not for a release being packaged: it isn't installed here.
[ -z "${APP_DATA:-}" ] && [ -x "$lsregister" ] && "$lsregister" -f "$app" >/dev/null 2>&1 || true
echo "$app"
