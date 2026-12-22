#!/bin/bash
# Compare the simulated transaction with a real `zypper dup --dry-run`.
#
# zypper insists on root, so it runs in a private user and mount namespace on copies of
# zypp's cache. Nothing on the system is written and no privileges are gained.
set -euo pipefail

tool=${1:-$(dirname "$0")/../build/willitboot}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/cache" "$work/lib"
cp -R /var/cache/zypp/{solv,raw} "$work/cache"
cp -R /var/lib/zypp/. "$work/lib" 2>/dev/null || true

export work LC_ALL=C
unshare --user --map-root-user --mount bash -c '
    for dir in /run /var/log /var/tmp; do mount -t tmpfs tmpfs "$dir"; done
    mount --bind "$work/cache" /var/cache/zypp
    mount --bind "$work/lib" /var/lib/zypp
    zypper --non-interactive --no-refresh dup --dry-run --details
' > "$work/zypper.txt" 2>&1 || { tail -20 "$work/zypper.txt"; exit 1; }

# Section headers say what happens; package names are the unindented lines below them, versions follow.
awk '
    /^The following .*packages? .*upgraded/   { verb = "upgrade"; next }
    /^The following .*packages? .*downgraded/ { verb = "downgrade"; next }
    /^The following .*NEW packages?/          { verb = "install"; next }
    /^The following .*packages? .*REMOVED/    { verb = "remove"; next }
    /^The following .*packages? .*(change|reinstalled)/ { verb = "replace"; next }
    /^The following|^[0-9]+ .*packages? /     { verb = ""; next }
    /^$/                                      { verb = ""; next }
    verb && /^[^[:space:]]/                   { name = $1; next }
    # The line below a name: "1.0-1 -> 1.1-1  x86_64  repo  vendor", or one version.
    verb && name { print verb, name, (verb == "remove" ? "-" : $2 == "->" ? $3 : $1); name = "" }
' "$work/zypper.txt" | sort > "$work/expected"
"$tool" --list | awk '{ print $1, $2, $4 }' | sort > "$work/actual"

echo "zypper: $(wc -l < "$work/expected") changes, willitboot: $(wc -l < "$work/actual")"
diff "$work/expected" "$work/actual" && echo "identical"
