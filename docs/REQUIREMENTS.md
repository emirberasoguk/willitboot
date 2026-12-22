# Requirements

Every check has an id. Tests name the id they cover, so `grep -rn R4 src tests` shows
where a requirement lives.

## Purpose

Say, before `zypper dup` or `pacman -Syu` runs, what would break the **next boot**. Report only: willitboot
never installs, locks, refreshes or deletes anything.

## Functional

| id | requirement | result when violated |
|----|-------------|----------------------|
| R1 | Simulate the update with the package manager's own library (libsolv, libalpm) from its own cache, without root and without network | error, exit 1 |
| R2 | Tell when the simulation is based on incomplete or old data: an enabled repo with no cache, an unreadable configuration file, a lock that is not understood; metadata of any enabled repo older than 3 days, or an installed-package cache older than the real database | `!` and exit 1; the last two only `!` |
| R3 | Report dependency problems the package manager would stop at. If the solver gave no result, say nothing about the system after the update | `!` and exit 1 |
| R4 | Every prebuilt kernel module package must work with the newest kernel left after the update. openSUSE: built for it, or all its `ksym()` requirements provided by it. Arch: installed files name the same release; for a package that is not installed yet, build dates decide which kernel it belongs to | `✗` |
| R5 | The NVIDIA module that each kernel loads and the NVIDIA userspace must be the same driver version after the update | `✗` |
| R6 | DKMS modules need the headers of the newest kernel, and where they are built at boot (openSUSE) `dkms.service` must be enabled | `!`, `✗` for an NVIDIA module and a kernel that the update brings |
| R7 | The update must not remove a package the boot depends on (last kernel, dracut, systemd, bootloader tools, an NVIDIA module). A driver replaced by one with another name is not lost | `✗` |
| R8 | A rollback point must exist: `/` on btrfs, snapper or timeshift set up, and a package that snapshots before updates. `/` must not be a read-only snapshot | `!`, read-only `✗` |
| R9 | `/` must have room for the download plus the growth in installed size | `✗` |
| R10 | The boot partition must have room for one more kernel and initrd when the update brings a kernel. Without root this is an estimate and says so. Where the new kernel overwrites the old one it is a risk, not a certainty | `!`, measured and certain `✗` |
| R11 | The boot loader in use must have its tools installed after the update. On Arch an update of `grub` does not update the copy that boots, so it asks for `grub-install` | `✗`, `!`, unknown loader `!` |
| R12 | A boot partition listed in `/etc/fstab` must be mounted, or the new kernel lands in the wrong place | `✗` |

## Output and exit status

- Same style as hotspotd: `✓`, `!`, `✗`, detail lines, and a `fix:` line for whatever the user can act on.
- Colour only on a terminal, never with `NO_COLOR`.
- Exit `0`: nothing blocks. `1`: willitboot could not check, or something is missing that could hide a `✗`. `2`: at least one `✗`.
- Something that could not be read is reported as unknown, never as `✓`.

## Non-functional

- C++20 and the package manager's library, no other runtime dependency. One backend per build.
- Under 2 seconds with a full Tumbleweed repository set.
- Decision logic (`checks.cpp`) does no I/O, so every check is testable without the hardware.

## Out of scope for now

- Running or wrapping the update.
- Rolling distributions that use neither zypper nor pacman.
- NVIDIA cards that a new driver no longer supports.
- Proprietary NVIDIA modules compiled at install time: detected and reported as `!`, not judged.
