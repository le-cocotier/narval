#!/bin/bash
#
# Builds the macOS release files from this checkout, into dist/ (or the
# folder given as the second argument):
#   Narval-<version>-macos-universal.dmg     Narval.app, the window app
#   narval-<version>-macos-universal.tar.gz  the terminal narval (bin/ + share/)
#
#   packaging/macos/build-packages.sh 4.3.2 [outdir]
#
# Both run on Apple Silicon and Intel, on macOS 11 or later, with nothing
# else installed. For that, SDL3, SDL3_ttf, FreeType and libpng are built
# from source and linked statically: Homebrew's libraries only run on the
# macOS version they were built on, or newer. They are downloaded once into
# build/macos-deps (NARVAL_MACOS_DEPS to put them elsewhere).
#
# Needs the Xcode command line tools, and meson, ninja, cmake and
# pkg-config (brew install meson ninja cmake pkg-config). Run on every v* tag
# by .gitea/workflows/release-windows.yml and .github/workflows/release.yml.

set -euo pipefail
umask 022

VERSION="${1:?usage: $0 VERSION [OUTDIR]}"
VERSION="${VERSION#v}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$(mkdir -p "${2:-$ROOT/dist}" && cd "${2:-$ROOT/dist}" && pwd)"
DEPS="${NARVAL_MACOS_DEPS:-$ROOT/build/macos-deps}"
PREFIX="$DEPS/prefix"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
JOBS="$(sysctl -n hw.ncpu)"

# The oldest macOS the release runs on (packaging/macos/Info.plist says the
# same).
export MACOSX_DEPLOYMENT_TARGET=11.0

# --- the libraries ------------------------------------------------------------
# name version sha256 url
fetch() {
    local tarball="$DEPS/$1-$2.tar.gz"
    [ -f "$tarball" ] || curl -fsSL --retry 3 -o "$tarball" "$4"
    echo "$3  $tarball" | shasum -a 256 -c - >/dev/null ||
        { echo "$tarball: wrong checksum (delete it to download it again)" >&2; exit 1; }
    rm -rf "${DEPS:?}/src/$1"
    mkdir -p "$DEPS/src/$1"
    tar -xzf "$tarball" -C "$DEPS/src/$1" --strip-components=1
}

# name [cmake options]
build_lib() {
    local name="$1"
    shift
    echo "Building $name"
    cmake -S "$DEPS/src/$name" -B "$DEPS/src/$name/build" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" \
        -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET" \
        -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib \
        -DCMAKE_PREFIX_PATH="$PREFIX" \
        -DCMAKE_IGNORE_PREFIX_PATH="/opt/homebrew;/usr/local" \
        -DBUILD_SHARED_LIBS=OFF "$@" >"$WORK/$name.log" 2>&1 &&
        cmake --build "$DEPS/src/$name/build" --parallel "$JOBS" >>"$WORK/$name.log" 2>&1 &&
        cmake --install "$DEPS/src/$name/build" >>"$WORK/$name.log" 2>&1 ||
        { tail -50 "$WORK/$name.log" >&2; echo "Building $name failed" >&2; exit 1; }
}

LIBPNG=1.6.59
FREETYPE=2.14.3
SDL3=3.4.2      # the versions packaging/windows/build-zip.sh uses
SDL3_TTF=3.2.2
STAMP="$PREFIX/narval-deps-$LIBPNG-$FREETYPE-$SDL3-$SDL3_TTF-$MACOSX_DEPLOYMENT_TARGET"

if [ ! -f "$STAMP" ]; then
    rm -rf "${PREFIX:?}"
    mkdir -p "$PREFIX/lib/pkgconfig"
    fetch libpng "$LIBPNG" 2540302a1844ad2b2b501977abecfa850f265f97b78f065a712ab4074a89f5b5 \
        "https://github.com/pnggroup/libpng/archive/refs/tags/v$LIBPNG.tar.gz"
    fetch freetype "$FREETYPE" dc49de6b01a266eef4876a4dd34d9842c475d3e28ff2eff63bd2fb760ab56261 \
        "https://github.com/freetype/freetype/archive/refs/tags/VER-${FREETYPE//./-}.tar.gz"
    fetch SDL3 "$SDL3" ef39a2e3f9a8a78296c40da701967dd1b0d0d6e267e483863ce70f8a03b4050c \
        "https://github.com/libsdl-org/SDL/releases/download/release-$SDL3/SDL3-$SDL3.tar.gz"
    fetch SDL3_ttf "$SDL3_TTF" 63547d58d0185c833213885b635a2c0548201cc8f301e6587c0be1a67e1e045d \
        "https://github.com/libsdl-org/SDL_ttf/releases/download/release-$SDL3_TTF/SDL3_ttf-$SDL3_TTF.tar.gz"

    # libpng: FreeType needs it for colour emoji. Its SIMD code doesn't
    # build for two architectures at once.
    build_lib libpng -DPNG_SHARED=OFF -DPNG_TESTS=OFF -DPNG_TOOLS=OFF \
        -DPNG_FRAMEWORK=OFF -DPNG_HARDWARE_OPTIMIZATIONS=OFF
    build_lib freetype -DFT_REQUIRE_PNG=ON -DFT_REQUIRE_ZLIB=ON \
        -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_BROTLI=ON -DFT_DISABLE_HARFBUZZ=ON
    build_lib SDL3 -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF
    # narval draws one character at a time: no text shaping (HarfBuzz), and
    # Apple's emoji font is bitmaps, not SVG (plutosvg).
    build_lib SDL3_ttf -DSDLTTF_VENDORED=OFF -DSDLTTF_HARFBUZZ=OFF \
        -DSDLTTF_PLUTOSVG=OFF -DSDLTTF_SAMPLES=OFF
    # macOS ships zlib without a .pc file, and freetype2.pc asks for one.
    printf 'Name: zlib\nDescription: the system zlib\nVersion: 1.2\nLibs: -lz\n' \
        >"$PREFIX/lib/pkgconfig/zlib.pc"
    rm -rf "${DEPS:?}/src"
    touch "$STAMP"
fi

# --- narval, once per architecture --------------------------------------------
# name cpu_family
build_arch() {
    cat >"$WORK/$1.ini" <<INI
[binaries]
c = ['clang', '-arch', '$1']
strip = 'strip'
pkg-config = 'pkg-config'

[properties]
# Only the libraries built above, never Homebrew's.
pkg_config_libdir = ['$PREFIX/lib/pkgconfig']

[host_machine]
system = 'darwin'
cpu_family = '$2'
cpu = '$2'
endian = 'little'
INI
    echo "Building narval for $1"
    meson setup "$WORK/build-$1" "$ROOT" --cross-file "$WORK/$1.ini" \
        --buildtype=release --prefix=/usr/local -Dprefer_static=true -Dgui=enabled
    meson compile -C "$WORK/build-$1" narval:executable narval-gui:executable
}
build_arch arm64 aarch64
build_arch x86_64 x86_64

# The default config, packages and assets, as meson installs them.
meson compile -C "$WORK/build-arm64" >/dev/null
DESTDIR="$WORK/root" meson install -C "$WORK/build-arm64" --no-rebuild >/dev/null

mkdir -p "$WORK/universal"
for BIN in narval narval-gui; do
    for ARCH in arm64 x86_64; do
        strip -o "$WORK/$BIN-$ARCH" "$WORK/build-$ARCH/$BIN"
    done
    lipo -create "$WORK/$BIN-arm64" "$WORK/$BIN-x86_64" -output "$WORK/universal/$BIN"
    # Ad hoc: Apple Silicon runs nothing unsigned.
    codesign --force --sign - "$WORK/universal/$BIN"
    # Anything outside the system would be missing on someone else's Mac.
    if otool -arch all -L "$WORK/universal/$BIN" | grep '^	' |
        grep -v -e '^	/usr/lib/' -e '^	/System/Library/'; then
        echo "$BIN links the libraries above, which macOS doesn't have" >&2
        exit 1
    fi
done

# --- the terminal narval ------------------------------------------------------
NAME="narval-$VERSION-macos-universal"
STAGE="$WORK/$NAME"
mkdir -p "$STAGE/bin" "$STAGE/share"
cp "$WORK/universal/narval" "$STAGE/bin/"
cp -R "$WORK/root/usr/local/share/narval" "$STAGE/share/"
cp "$ROOT/README.md" "$ROOT/LICENSE" "$STAGE/"
COPYFILE_DISABLE=1 tar -C "$WORK" -czf "$OUT/$NAME.tar.gz" "$NAME"

# --- Narval.app, in a disk image ----------------------------------------------
mkdir -p "$WORK/dmg"
APP_DATA="$STAGE/share/narval" "$ROOT/packaging/macos/make-app.sh" \
    "$WORK/universal/narval-gui" "$WORK/dmg/Narval.app" "$VERSION" >/dev/null
ln -s /Applications "$WORK/dmg/Applications"
hdiutil create -volname "Narval $VERSION" -srcfolder "$WORK/dmg" -fs HFS+ -format UDZO -ov \
    "$OUT/Narval-$VERSION-macos-universal.dmg" >/dev/null

ls -l "$OUT/$NAME.tar.gz" "$OUT/Narval-$VERSION-macos-universal.dmg"
