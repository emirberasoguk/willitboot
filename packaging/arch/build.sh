#!/bin/bash
# Builds the Arch package from this checkout, installs it and runs it. For a clean Arch container,
# as root; makepkg itself runs as a user of its own.
# usage: packaging/arch/build.sh OUTPUT_DIR
set -euo pipefail

mkdir -p "$1"
out=$(realpath "$1")
cd "$(dirname "$0")/../.."
version=$(sed -n 's/^project(.* VERSION \([^ ]*\) .*/\1/p' CMakeLists.txt)
grep -qx "pkgver=$version" packaging/arch/PKGBUILD || { echo "PKGBUILD is not at version $version"; exit 1; }

work=$(mktemp -d)
cp packaging/arch/PKGBUILD "$work"
# makepkg takes this file instead of downloading the tag.
tar --exclude=./.git --exclude=./build --transform "s,^\.,willitboot-$version," \
    -czf "$work/willitboot-$version.tar.gz" .
useradd --system builder
chown -R builder "$work"
(cd "$work" && runuser -u builder -- env HOME="$work" PKGEXT=.pkg.tar.zst makepkg)

pacman -U --noconfirm "$work"/*.pkg.tar.zst
[ "$(willitboot --version)" = "willitboot $version" ]
cp "$work"/*.pkg.tar.zst "$out"
