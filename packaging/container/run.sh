#!/bin/sh
# Runs a command on this checkout inside the Linux build image (Dockerfile
# here), with Docker: OrbStack or Docker Desktop on a Mac.
#
#   packaging/container/run.sh packaging/linux/build-packages.sh 4.3.2 dist
set -eu

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"

# OrbStack may not be running yet.
if ! docker info >/dev/null 2>&1 && command -v orb >/dev/null 2>&1; then
    orb start
fi
docker build -q -t narval-release "$here" >/dev/null
exec docker run --rm -v "$root:/src" -w /src narval-release "$@"
