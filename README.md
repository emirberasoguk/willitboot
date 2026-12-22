# willitboot

Will this machine still boot properly after the update? Find out **before** you install it.

willitboot simulates the system update and checks what would be left installed: kernel modules
that do not fit the new kernel, missing boot packages, a full boot partition, no way to roll back.
It is meant for rolling-release distributions: openSUSE Tumbleweed and Arch Linux.

[![test](https://github.com/emirberasoguk/willitboot/actions/workflows/test.yml/badge.svg)](https://github.com/emirberasoguk/willitboot/actions/workflows/test.yml)
[![license: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

```console
$ willitboot
willitboot  (150 package changes, running 7.3.8-1-default)
  ✓ nvidia-open-driver-G06-signed-kmp-default matches kernel 7.3.9-1-default
  ✓ NVIDIA module and userspace are both 580.196.11
  ✓ DKMS can build for 7.3.9-1-default
      openrazer-driver: built by dkms.service on the first boot of that kernel.
  ✓ The update takes a snapshot first
  ✓ Enough space on /
      326 MiB needed, 69.0 GiB free
  ✓ Boot loader grub2-bls keeps its tools

nothing blocks the update
```

It changes nothing, needs no root and no network, and takes about half a second.

> **Status:** early. On Tumbleweed it was checked on one real machine (NVIDIA open driver, GRUB
> with BLS, btrfs) against zypper's own dry run. On Arch it was only checked in a container so far,
> against pacman, on a real kernel update from the Arch archive. CachyOS, EndeavourOS, Manjaro and
> Artix were checked the same way with their own repositories, on an artificial older system.
> [docs/REQUIREMENTS.md](docs/REQUIREMENTS.md) has the exact rules.

## Why the package manager does not warn you

A prebuilt NVIDIA module is made for one kernel, but its package does not insist on it:

- **Tumbleweed:** the package only requires the kernel symbols it was built against. The previous
  kernel stays installed and still provides them.
- **Arch:** `nvidia-open` depends on `linux`, without a version.

So when a new kernel arrives without the matching module, every dependency is satisfied, the
package manager reports no problem, and the next boot starts without a GPU driver.

willitboot runs the package manager's own solver on its cached metadata, then looks at what is
left installed afterwards:

- kernel modules that do not fit the newest kernel
- NVIDIA userspace and kernel module at different versions
- DKMS modules without headers for the new kernel
- removal of packages the boot depends on
- no snapshot to roll back to
- no room on `/` or on the boot partition
- a boot loader that would lose its tools, or a boot partition that is not mounted

## Install

The packages are for x86_64 and are not signed. The links always point to the latest
[release](https://github.com/emirberasoguk/willitboot/releases).

**openSUSE Tumbleweed** ([RPM](https://github.com/emirberasoguk/willitboot/releases/latest/download/willitboot-tumbleweed.x86_64.rpm))

```sh
curl -fLO https://github.com/emirberasoguk/willitboot/releases/latest/download/willitboot-tumbleweed.x86_64.rpm
sudo zypper install --allow-unsigned-rpm ./willitboot-tumbleweed.x86_64.rpm
```

**Arch and derivatives** ([package](https://github.com/emirberasoguk/willitboot/releases/latest/download/willitboot-arch-x86_64.pkg.tar.zst))

```sh
curl -fLO https://github.com/emirberasoguk/willitboot/releases/latest/download/willitboot-arch-x86_64.pkg.tar.zst
sudo pacman -U ./willitboot-arch-x86_64.pkg.tar.zst
```

If pacman says that `libalpm.so` is missing, your pacman is older or newer than the package. Build
from source then.

## Build

```console
$ sudo zypper install gcc-c++ cmake ninja libsolv-devel     # Tumbleweed
$ sudo pacman -S --needed base-devel cmake ninja            # Arch
$ cmake -B build -G Ninja && cmake --build build
$ ./build/willitboot
```

Make the metadata fresh first: `sudo zypper refresh` on Tumbleweed, `checkupdates` (from
pacman-contrib) on Arch. willitboot reads the private copy that `checkupdates` keeps, so there is
no need for a risky `pacman -Sy`.

Exit status: `0` nothing blocks, `1` could not check all of it, `2` do not update yet. So the
update can wait for it. Keep zypper from refreshing in between, or it installs something else than
what was checked:

```console
$ sudo zypper refresh && willitboot && sudo zypper --no-refresh dup
```

On Arch run it as your own user: with `sudo` it does not see the copy that `checkupdates` made.

## Limits

- Free space on the EFI partition is an estimate unless you run it as root.
- NVIDIA packages that compile their module during installation are reported, not judged.
- Package locks limited to a version or repository are not understood: exit status 1.
- When the package manager would stop with a question, the answer is yours, so that is exit status 1 too.
- On Arch, whether a module fits a kernel that is not installed yet is decided by build dates.

`tests/compare-zypper.sh` compares the simulation with a real `zypper dup --dry-run` on your
machine, without root. If they differ, that output is the most useful bug report.
`tests/containers/run.sh` builds and tests on all of these distributions with podman.

Sibling project: [hotspotd](https://github.com/emirberasoguk/hotspotd).
