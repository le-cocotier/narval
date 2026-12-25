#!/bin/sh
# Sets a new version number everywhere it is written, commits that, and tags it.
#
#     tools/release.sh [options] VERSION        VERSION is 4.3.0 or v4.3.0
#
#   --dry-run    show what would change and do nothing
#   --no-tag     change the files and commit, but do not tag
#   --no-commit  only change the files (implies --no-tag)
#   --push       also push the current branch and the new tag to origin
#   -h, --help   this text
#
# Where the version is written (all of them are changed, none is skipped silently):
#   meson.build                  project(... version : ...)
#   NARVAL_VERSION               #define in define.h (found with git grep)
#   site/index.html              "softwareVersion" and the footer
#   assets/narval.txt            the splash screen's "NARVAL - VERSION" lines
#
# The commit is "version X.Y.Z" and holds only those files, so anything else you
# have modified or staged stays as it was. The tag is an annotated "vX.Y.Z" on
# that commit. Nothing is pushed unless you pass --push (a "v*" tag starts the
# release workflows, see docs/WORKFLOW.md section 7).

set -eu

usage() { sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//'; }
die() { printf 'release.sh: %s\n' "$*" >&2; exit 1; }

dry=0 tag=1 commit=1 push=0 version=""
while [ $# -gt 0 ]; do
  case "$1" in
    --dry-run)   dry=1 ;;
    --no-tag)    tag=0 ;;
    --no-commit) commit=0; tag=0 ;;
    --push)      push=1 ;;
    -h|--help)   usage; exit 0 ;;
    -*)          die "unknown option $1 (see --help)" ;;
    *)           [ -z "$version" ] || die "one version only"; version="$1" ;;
  esac
  shift
done
[ -n "$version" ] || { usage >&2; exit 2; }

version="${version#v}"
printf '%s\n' "$version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' \
  || die "\"$version\" is not a version like 4.3.0"
tagname="v$version"
if [ "$push" -eq 1 ] && [ "$commit" -eq 0 ]; then die "--push and --no-commit do not go together"; fi

cd "$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"

header=$(git grep -l '^#define NARVAL_VERSION' -- '*.h' | head -n 1)
[ -n "$header" ] || die "no #define NARVAL_VERSION found in a tracked header"

# Each entry: file | sed expression | pattern the file must match afterwards.
# $version only holds digits and dots, so it is safe inside sed.
tmp=$(mktemp -d "${TMPDIR:-/tmp}/narval-release.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' INT TERM

edits="meson.build
$header
site/index.html
assets/narval.txt"

expr_for() {
  case "$1" in
    meson.build)
      echo "/^project(/,/)/ s/\\(version *: *\\)'[^']*'/\\1'$version'/" ;;
    "$header")
      echo "s/^\\(#define NARVAL_VERSION \\)\"[^\"]*\"/\\1\"$version\"/" ;;
    site/index.html)
      echo "s/\\(\"softwareVersion\": \\)\"[^\"]*\"/\\1\"$version\"/;s/Narval [0-9][^ ]* · MIT license/Narval $version · MIT license/" ;;
    assets/narval.txt)
      echo "s/\\(NARVAL - VERSION \\)[0-9][^ ]*/\\1$version/" ;;
  esac
}

# How many places in the file should now say the version.
expect_for() {
  case "$1" in
    site/index.html) echo 2 ;;
    assets/narval.txt) echo 2 ;; # one per size of the drawing
    *)               echo 1 ;;
  esac
}

# What the file says now, for the report.
current_of() {
  case "$1" in
    meson.build) sed -n "/^project(/,/)/ s/.*version *: *'\\([^']*\\)'.*/\\1/p" "$1" | head -n 1 ;;
    "$header")   sed -n 's/^#define NARVAL_VERSION "\(.*\)"/\1/p' "$1" ;;
    site/index.html) sed -n 's/.*"softwareVersion": "\([^"]*\)".*/\1/p' "$1" ;;
    assets/narval.txt) sed -n 's/.*NARVAL - VERSION \([^ ]*\).*/\1/p' "$1" | head -n 1 ;;
  esac
}

# Checks before touching anything.
if [ "$commit" -eq 1 ] && [ "$dry" -eq 0 ]; then
  # shellcheck disable=SC2086
  dirty=$(git status --porcelain -- $(echo "$edits" | tr '\n' ' '))
  [ -z "$dirty" ] || die "these files have uncommitted changes, commit or stash them first:
$dirty"
fi
if git rev-parse -q --verify "refs/tags/$tagname" >/dev/null; then
  [ "$tag" -eq 0 ] || die "tag $tagname already exists"
fi
git rev-parse -q --verify HEAD >/dev/null || die "no commit yet"

# Compute every new file in the temp dir first, and check the result, so a
# pattern that no longer matches stops the script before anything is changed.
changed=""
n=0
for f in $edits; do
  [ -f "$f" ] || die "$f not found"
  n=$((n + 1))
  sed "$(expr_for "$f")" "$f" > "$tmp/$n"
  want=$(expect_for "$f")
  got=$(grep -c -F -e "$version" "$tmp/$n" || true)
  [ "$got" -ge "$want" ] || die "$f: could not write $version (the pattern in tools/release.sh no longer matches)"
  now=$(current_of "$f")
  [ -n "$now" ] || die "$f: could not read the current version"
  printf '  %-26s %s -> %s\n' "$f" "$now" "$version"
  if ! cmp -s "$f" "$tmp/$n"; then changed="$changed $f"; fi
done

branch=$(git symbolic-ref -q --short HEAD || echo "(detached HEAD)")
if [ "$push" -eq 1 ] && [ "$branch" = "(detached HEAD)" ]; then die "--push needs a branch, not a detached HEAD"; fi
if [ "$dry" -eq 1 ]; then
  n=0
  for f in $edits; do n=$((n + 1)); diff -u -L "$f" -L "$f (new)" "$f" "$tmp/$n" || true; done
  echo
  echo "dry run: on $branch, would commit${changed:- nothing (already at $version)} and tag $tagname"
  exit 0
fi

# Write the files (cat keeps their mode and ownership).
n=0
for f in $edits; do n=$((n + 1)); cat "$tmp/$n" > "$f"; done

if [ "$commit" -eq 1 ] && [ -n "$changed" ]; then
  # shellcheck disable=SC2086
  git commit -q -m "version $version" -- $changed
  echo "committed on $branch: $(git log -1 --format='%h %s')"
elif [ "$commit" -eq 1 ]; then
  echo "files already say $version, nothing to commit"
fi
if [ "$tag" -eq 1 ]; then
  git tag -a "$tagname" -m "Narval $version"
  echo "tagged $tagname at $(git rev-parse --short HEAD)"
fi

if [ "$push" -eq 1 ] && [ "$commit" -eq 1 ]; then
  git push origin "$branch"
  [ "$tag" -eq 0 ] || git push origin "$tagname"
elif [ "$tag" -eq 1 ]; then
  echo "not pushed. To release: git push origin $branch $tagname"
fi
