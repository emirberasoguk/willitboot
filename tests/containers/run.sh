#!/bin/bash
# Build and test in clean containers, at the same time.
# usage: tests/containers/run.sh [arch|tumbleweed|artix|cachyos|endeavouros|manjaro]...
#
# arch and tumbleweed also run in CI. The others follow repositories that change every day; podman
# reuses their images, so remove an image to test against newer packages.
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1

[ $# -gt 0 ] || set -- arch tumbleweed
logs=$(mktemp -d)

image() { podman build -q -t "willitboot-$1" -f "tests/containers/$2.Containerfile" "${@:3}" tests/containers; }

one() {
    local name=$1 update=''
    # What to update: the userspace driver, then module:kernel pairs.
    case $name in
        tumbleweed) ;;
        arch) update="nvidia-utils nvidia-open:linux nvidia-open-lts:linux-lts" ;;
        artix | endeavouros) update="nvidia-utils nvidia-open:linux" ;;
        cachyos) update="nvidia-utils linux-cachyos-nvidia-open:linux-cachyos linux-cachyos-lts-nvidia-open:linux-cachyos-lts" ;;
        manjaro) update="nvidia-utils linux618-nvidia-open:linux618 linux73-nvidia-open:linux73" ;;
        *) echo "unknown distribution $name"; return 1 ;;
    esac
    case $name in
        arch | tumbleweed) image "$name" "$name" || return 1 ;;
        *) image "$name" arch-derivative --build-arg "NAME=$name" --build-arg "PACKAGES=${update//:/ }" || return 1 ;;
    esac
    podman run --rm -e CMAKE_BUILD_PARALLEL_LEVEL=4 -v "$PWD:/src:ro" "willitboot-$name" bash -ec "
        mkdir /work; cd /src; tar --exclude=./build --exclude=./.git -cf - . | tar -xf - -C /work; cd /work
        cmake -B build -G Ninja '-DCMAKE_CXX_FLAGS=-Werror -fsanitize=address,undefined'
        cmake --build build
        ctest --test-dir build --output-on-failure
        shellcheck -S info tests/*.sh tests/containers/*.sh packaging/arch/*.sh
        [ -z '$update' ] || tests/arch-update.sh build/willitboot $update"
}

# The derivatives build on the Arch image.
[[ " $* " =~ \ (artix|cachyos|endeavouros|manjaro)\  ]] && { image arch arch > "$logs/image" 2>&1 || cat "$logs/image"; }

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
