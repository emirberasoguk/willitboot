#!/bin/bash
# Build and test in clean containers of every supported distribution, at the same time.
# usage: tests/containers/run.sh [arch|tumbleweed]...
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1

[ $# -gt 0 ] || set -- arch tumbleweed
logs=$(mktemp -d)

one() {
    local name=$1 extra=
    [ "$name" = arch ] && extra="tests/arch-update.sh build/willitboot"
    podman build -q -t "willitboot-$name" -f "tests/containers/$name.Containerfile" tests/containers &&
        podman run --rm -e CMAKE_BUILD_PARALLEL_LEVEL=4 -v "$PWD:/src:ro" "willitboot-$name" bash -ec "
            mkdir /work; cd /src; tar --exclude=./build --exclude=./.git -cf - . | tar -xf - -C /work; cd /work
            cmake -B build -G Ninja '-DCMAKE_CXX_FLAGS=-Werror -fsanitize=address,undefined'
            cmake --build build
            ctest --test-dir build --output-on-failure
            shellcheck tests/*.sh tests/containers/*.sh
            $extra"
}

declare -A jobs
for name; do
    one "$name" > "$logs/$name" 2>&1 &
    jobs[$name]=$!
done
failed=0
for name; do
    if wait "${jobs[$name]}"; then echo "$name: passed"; else
        failed=1; echo "$name: FAILED"; tail -40 "$logs/$name"
    fi
done
echo "logs: $logs"
exit $failed
