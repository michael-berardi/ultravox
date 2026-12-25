# What an UltraVox AppImage for x86-64 is built in, on an arm64 Mac without an emulator; clack/tools/package.py makes and uses it.
# Ubuntu 22.04 is the oldest that UltraVox runs on. The stage `tools` makes Clack and Bezel for the processor that is there, the
# last one compiles UltraVox with them for x86-64. The two need the same development files for different processors, which Ubuntu
# does not install together.
FROM ubuntu:22.04 AS base
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends build-essential ca-certificates curl file libcurl4-openssl-dev pkg-config

FROM base AS tools
RUN apt-get install -y --no-install-recommends libgtk-3-dev libwebkit2gtk-4.1-dev && rm -rf /var/lib/apt/lists/*

FROM base
RUN set -e; . /etc/os-release; \
    sed -i 's/^deb /deb [arch=arm64] /' /etc/apt/sources.list; \
    for part in "" -updates -security; do echo "deb [arch=amd64] http://archive.ubuntu.com/ubuntu $VERSION_CODENAME$part main universe" >> /etc/apt/sources.list; done; \
    dpkg --add-architecture amd64; apt-get update; \
    apt-get install -y --no-install-recommends desktop-file-utils g++-x86-64-linux-gnu perl python3.11 squashfs-tools \
        libgtk-3-0 libwebkit2gtk-4.1-0 libgtk-3-dev:amd64 libwebkit2gtk-4.1-dev:amd64; \
    rm -rf /var/lib/apt/lists/*
# pkg-config names the files for x86-64 only.
ENV PKG_CONFIG_LIBDIR=/usr/lib/x86_64-linux-gnu/pkgconfig:/usr/share/pkgconfig
