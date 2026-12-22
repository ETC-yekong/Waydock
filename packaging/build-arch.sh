#!/bin/sh
# Build an Arch Linux package from the committed source tree.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ver=$(sed -n 's/^set(WAYDOCK_VERSION "\(.*\)")$/\1/p' "$root/CMakeLists.txt")
if [ -z "$ver" ]; then
    echo "could not read WAYDOCK_VERSION from CMakeLists.txt" >&2
    exit 1
fi
pkgver=$(printf '%s\n' "$ver" | sed 's/-dev$/.dev/; s/-stable$/.stable/')

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# The source archive is built from HEAD so uncommitted local changes (such as
# a personal config/waydock.conf) are not shipped in the package.
git -C "$root" archive --format=tar.gz \
    --prefix="waydock-$ver/" -o "$work/waydock-$ver.tar.gz" HEAD
cp "$root/packaging/PKGBUILD" "$work/PKGBUILD"
sed -i "s/^pkgver=.*/pkgver=$pkgver/; s/^_appver=.*/_appver=$ver/" \
    "$work/PKGBUILD"

mkdir -p "$root/dist"
(
    cd "$work"
    makepkg -f
)
pkg=$(ls "$work"/waydock-*.pkg.tar.zst | grep -v -- '-debug-' | head -n 1)
cp "$pkg" "$root/dist/"
echo "built $root/dist/$(basename "$pkg")"
