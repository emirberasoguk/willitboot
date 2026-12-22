#!/bin/bash
# Checks the Arch backend against pacman itself, on the real kernel update prepared in /old by
# tests/containers/arch.Containerfile. Runs inside that container: tests/containers/run.sh
set -euo pipefail

tool=${1:-build/willitboot}
conf=/old/etc/pacman.conf
db=/old/var/lib/pacman
work=$(mktemp -d)
cp "$conf" "$work/original.conf"
trap 'cp "$work/original.conf" "$conf"; rm -rf "$work"' EXIT

say() { printf '\n== %s\n' "$1"; }
die() { echo "FAILED: $1"; exit 1; }
pac() { pacman --config "$conf" --root /old --dbpath "$db" --noconfirm "$@"; }

compare() {
    pac -Sup --print-format '%n %v' | grep -E '^[^ :]+ [^ ]+$' | sort > "$work/expected"
    "$tool" --root /old --list | awk '$1 != "remove" { print $2, $4 }' | sort > "$work/actual"
    echo "pacman: $(wc -l < "$work/expected") packages, willitboot: $(wc -l < "$work/actual")"
    [ -s "$work/expected" ] || die "nothing to update, the test proves nothing"
    diff "$work/expected" "$work/actual" || die "the lists differ"
}

report() {
    status=0
    "$tool" --root /old > "$work/report" || status=$?
    cat "$work/report"
}

expect() { grep -qF -- "$1" "$work/report" || die "missing in the report: $1"; }

# Which kernel a package's modules are really for, from pacman's file database.
modules_of() { pac -Fl "$1" | sed -n 's|^[^ ]* usr/lib/modules/\([^/]*\)/.*|\1|p' | sort -u; }

say "full update: same packages as pacman"
compare
report
for pair in "nvidia-open linux" "nvidia-open-lts linux-lts"; do
    read -r module kernel <<< "$pair"
    real=$(modules_of "$kernel")
    echo "$kernel is really $real, $module is really for $(modules_of "$module")"
    [ "$real" = "$(modules_of "$module")" ] || die "the archive itself is inconsistent"
    expect "$module matches kernel $real"
done

say "driver held back: pacman is content, the next boot is not"
sed -i '/^\[options\]/a IgnorePkg = nvidia-open nvidia-open-lts nvidia-utils' "$conf"
compare
report
[ "$status" = 2 ] || die "expected exit status 2, got $status"
expect "No nvidia-open for kernel $(modules_of linux)"
expect "No nvidia-open-lts for kernel $(modules_of linux-lts)"

say "kernel held back: the new driver does not fit the old kernel"
sed -i 's/^IgnorePkg.*/IgnorePkg = linux linux-lts/' "$conf"
compare
report
[ "$status" = 2 ] || die "expected exit status 2, got $status"
expect "is built for $(modules_of linux)."
expect "is built for $(modules_of linux-lts)."

say "only the module held back: pacman refuses"
sed -i 's/^IgnorePkg.*/IgnorePkg = nvidia-open/' "$conf"
if pac -Sup > /dev/null 2>&1; then die "pacman was expected to refuse"; fi
report
expect "dependency problem"

echo; echo "all passed"
