# The Linux machine that builds the Windows zip and the Linux packages when
# the release runs on a Mac (packaging/container/run.sh). Docker keeps the
# image, so the tools are downloaded once and not on every release.
# Debian 12: the .deb and .rpm can need the C library of the system they are
# built on, so an older one (glibc 2.36, also Raspberry Pi OS bookworm's).
FROM debian:12
# Both architectures of the packages: the one the machine isn't is
# cross-compiled.
RUN apt-get update \
    && apt-get install -y meson ninja-build gcc mingw-w64 pkg-config curl ca-certificates zip rpm \
    && case "$(dpkg --print-architecture)" in \
           arm64) apt-get install -y gcc-x86-64-linux-gnu ;; \
           *) apt-get install -y gcc-aarch64-linux-gnu ;; \
       esac \
    && rm -rf /var/lib/apt/lists/*
