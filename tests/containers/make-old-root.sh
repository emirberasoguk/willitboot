#!/bin/bash
# Make /old look like a system with an older kernel and driver, about to get the ones that the
# repositories in /old/etc/pacman.conf offer right now. For distributions without an archive.
#
# usage: make-old-root.sh PACKAGE...
#
# The entries of the installed packages are made from the repositories' own descriptions and file
# lists, with "0." in front of the versions and of the kernel release. Nothing is downloaded but
# the databases.
set -euo pipefail

db=/old/var/lib/pacman
mkdir -p "$db/local"
echo 9 > "$db/local/ALPM_DB_VERSION"
pac() { pacman --config /old/etc/pacman.conf --root /old --dbpath "$db" --noconfirm "$@"; }
for try in 1 2 3; do pac -Sy && pac -Fy && break; [ "$try" = 3 ] && exit 1; sleep 5; done > /dev/null

for name; do
    # The repository that pacman takes the package from, and its version there.
    read -r repo version < <(pac -Sddp --print-format '%r %v' "$name" | tail -1)
    old=$(sed 's/^\([0-9]*:\)\{0,1\}/&0./' <<< "$version")
    entry="$db/local/$name-$old"
    mkdir "$entry"
    # Exact requirements on other packages in the list have to name their old versions too.
    bsdtar -xOf "$db/sync/$repo.files" "$name-$version/desc" |
        sed "s/^$version\$/$old/; s/%ISIZE%/%SIZE%/; s/^\\([a-z0-9-]*[a-z0-9]\\)=\\([0-9]*:\\)\\{0,1\\}\\([0-9]\\)/\\1=\\20.\\3/" |
        awk '/^%BUILDDATE%/ { print; getline; print $1 - 90 * 86400; next } { print }' > "$entry/desc"
    bsdtar -xOf "$db/sync/$repo.files" "$name-$version/files" |
        sed 's|^usr/lib/modules/\([0-9]\)|usr/lib/modules/0.\1|' > "$entry/files"
done
pac -Q "$@"
