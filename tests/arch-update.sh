#!/bin/bash
# Checks the Arch backend against pacman itself, on the update prepared in /old. Runs inside a
# container: tests/containers/run.sh
#
# usage: arch-update.sh TOOL DRIVER MODULE:KERNEL...
set -euo pipefail

tool=$1 driver=$2
shift 2
modules=() kernels=()
for pair; do modules+=("${pair%:*}") kernels+=("${pair#*:}"); done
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
[ "$status" = 0 ] || die "expected exit status 0, got $status"
expect "NVIDIA module and userspace are both"
for i in "${!modules[@]}"; do
    real=$(modules_of "${kernels[i]}")
    echo "${kernels[i]} is really $real, ${modules[i]} is really for $(modules_of "${modules[i]}")"
    [ "$real" = "$(modules_of "${modules[i]}")" ] || die "the repository itself is inconsistent"
    expect "${modules[i]} matches kernel $real"
done

# Hold packages back. Either pacman refuses and the report has to say so, or pacman is content
# and the report has to say what it overlooks: the messages given as arguments.
held() {
    sed -i "s/^IgnorePkg.*/IgnorePkg = $1/" "$conf"
    shift
    if pac -Sup > /dev/null 2>&1; then
        echo "pacman is content"
        compare
        report
        [ "$status" = 2 ] || die "expected exit status 2, got $status"
        for message; do expect "$message"; done
    else
        echo "pacman refuses"
        report
        expect "dependency problem"
        [ "$status" = 1 ] || die "expected exit status 1, got $status"
    fi
}
sed -i '/^\[options\]/a IgnorePkg =' "$conf"

say "driver held back"
messages=()
for i in "${!modules[@]}"; do messages+=("No ${modules[i]} for kernel $(modules_of "${kernels[i]}")"); done
held "${modules[*]} $driver" "${messages[@]}"

say "kernel held back"
messages=()
for kernel in "${kernels[@]}"; do messages+=("is built for $(modules_of "$kernel")."); done
held "${kernels[*]}" "${messages[@]}"

say "only one module held back"
held "${modules[0]}" "No ${modules[0]} for kernel"

echo; echo "all passed"
