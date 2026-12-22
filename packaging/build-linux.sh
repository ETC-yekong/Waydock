#!/bin/sh
# Build the generic Linux x86_64 binary tarball (no desktop entry).
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ver=$(sed -n 's/^set(WAYDOCK_VERSION "\(.*\)")$/\1/p' "$root/CMakeLists.txt")
if [ -z "$ver" ]; then
    echo "could not read WAYDOCK_VERSION from CMakeLists.txt" >&2
    exit 1
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

mkdir -p "$work/gen" "$work/tree/waydock-$ver-linux-x86_64"
cd "$root"
for proto in wlr-layer-shell-unstable-v1 \
             wlr-foreign-toplevel-management-unstable-v1 \
             xdg-output-unstable-v1 xdg-shell; do
    wayland-scanner client-header "protocols/$proto.xml" \
        "$work/gen/$proto-client-protocol.h"
    wayland-scanner private-code "protocols/$proto.xml" \
        "$work/gen/$proto-protocol.c"
done

gcc -std=gnu11 -O2 -Wall -Wextra -DWAYDOCK_VERSION="\"$ver\"" \
    -I"$work/gen" -Isrc \
    $(pkg-config --cflags wayland-client cairo glib-2.0 librsvg-2.0 \
        xkbcommon fontconfig) \
    src/*.c "$work/gen"/*-protocol.c \
    $(pkg-config --libs wayland-client cairo glib-2.0 librsvg-2.0 \
        xkbcommon fontconfig) \
    -lm -o "$work/tree/waydock-$ver-linux-x86_64/waydock"
strip "$work/tree/waydock-$ver-linux-x86_64/waydock" 2>/dev/null || true

cp packaging/waydock.conf packaging/INSTALL.md README.md LICENSE \
    "$work/tree/waydock-$ver-linux-x86_64/"
cp -r docs "$work/tree/waydock-$ver-linux-x86_64/"
chmod 644 "$work/tree/waydock-$ver-linux-x86_64/docs/waydock.conf.example"
chmod 755 "$work/tree/waydock-$ver-linux-x86_64/waydock"
chmod 644 "$work/tree/waydock-$ver-linux-x86_64/waydock.conf" \
    "$work/tree/waydock-$ver-linux-x86_64/INSTALL.md" \
    "$work/tree/waydock-$ver-linux-x86_64/README.md" \
    "$work/tree/waydock-$ver-linux-x86_64/LICENSE"

mkdir -p "$root/dist"
tar -C "$work/tree" --owner=0 --group=0 --numeric-owner \
    -czf "$root/dist/waydock-$ver-linux-x86_64.tar.gz" \
    "waydock-$ver-linux-x86_64"
echo "built $root/dist/waydock-$ver-linux-x86_64.tar.gz"
