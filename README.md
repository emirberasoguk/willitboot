# dup-guard

Says what `zypper dup` would do to your **next boot**, before you run it.

[![license: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

```console
$ dup-guard
dup-guard  (150 package changes, running 7.3.8-1-default)
  ✓ nvidia-open-driver-G06-signed-kmp-default matches kernel 7.3.9-1-default
  ✓ NVIDIA module and userspace are both 580.196.11
  ✓ DKMS can build for 7.3.9-1-default
      openrazer-driver: built by dkms.service on the first boot of that kernel.
  ✓ zypper takes a snapshot before the update
  ✓ Enough space on /
      326 MiB needed, 69.0 GiB free
  ✓ Bootloader grub2-bls keeps its tools

nothing blocks the update
```

It changes nothing, needs no root and no network, and takes about half a second.

> **Status:** 0.1.0, openSUSE Tumbleweed only. Checked on one machine (NVIDIA open driver,
> GRUB with BLS, btrfs), where the simulated update was identical to zypper's own: 150 of 150
> changes. The failure cases are covered by tests that run the real solver on small made-up
> repositories. Arch is planned next.

## Why zypper does not warn you

An NVIDIA kernel module package does not depend on a kernel version. It only requires the
kernel symbols it was built against. Tumbleweed keeps the previous kernel installed, and that
kernel still provides those symbols. So when a new kernel reaches the repository before the
matching module does, every dependency is satisfied, zypper reports no problem, and the next
boot starts the new kernel without a GPU driver.

dup-guard runs the same solver on the same cached metadata, then looks at what is left
installed afterwards:

- kernel modules (KMP) that do not fit the newest kernel
- NVIDIA userspace and kernel module at different versions
- DKMS modules without headers for the new kernel
- removal of packages the boot depends on
- no snapshot to roll back to
- no room on `/` or on the boot partition
- a bootloader that would lose its tools

The exact rules are in [docs/REQUIREMENTS.md](docs/REQUIREMENTS.md).

## Build

```console
$ sudo zypper install gcc-c++ cmake ninja libsolv-devel
$ cmake -B build -G Ninja && cmake --build build
$ ./build/dup-guard
```

The metadata should be fresh, so run `sudo zypper refresh` first.

Exit status: `0` nothing blocks, `1` could not check, `2` do not update yet. That makes this
safe: `dup-guard && sudo zypper dup`.

## Limits

- Free space on the EFI partition is an estimate unless you run it as root.
- NVIDIA packages that compile their module during installation are reported, not judged.
- Package locks limited to a version or repository are reported and ignored.

`tests/compare-zypper.sh` compares the simulation with a real `zypper dup --dry-run` on your
machine, without root. If they differ, that output is the most useful bug report.

Sibling project: [hotspotd](https://github.com/emirberasoguk/hotspotd).
