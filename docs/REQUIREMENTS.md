# Requirements

Every check has an id. Tests name the id they cover, so `grep -rn R4 src tests` shows
where a requirement lives.

## Purpose

Say, before `zypper dup` runs, what would break the **next boot**. Report only: willitboot
never installs, locks, refreshes or deletes anything.

## Functional

| id | requirement | result when violated |
|----|-------------|----------------------|
| R1 | Simulate `zypper dup` with libsolv from zypp's own cache, without root and without network | error, exit 1 |
| R2 | Tell when the simulation is based on incomplete or old data: an enabled repo with no cache, metadata older than 3 days, or an RPM database newer than its cache | `!` |
| R3 | Report dependency problems zypper would stop and ask about | `!` |
| R4 | Every prebuilt kernel module package (KMP) must work with the newest kernel left after the update: built for it, or all its `ksym()` requirements provided by it | `✗` |
| R5 | The NVIDIA kernel module and the NVIDIA userspace must be the same driver version after the update | `✗` |
| R6 | DKMS modules need `kernel-<flavor>-devel` for the newest kernel, and `dkms.service` enabled to build them at boot | `!`, `✗` for an NVIDIA module |
| R7 | The update must not remove a package the boot depends on (last kernel, dracut, systemd, bootloader tools, an NVIDIA KMP) | `✗` |
| R8 | A rollback point must exist: `/` on btrfs, snapper configured for it, and the zypp plugin installed. `/` must not be a read-only snapshot | `!`, read-only `✗` |
| R9 | `/` must have room for the download plus the growth in installed size | `✗` |
| R10 | The boot partition must have room for one more kernel and initrd when the update adds a kernel. Without root this is an estimate and says so | `!`, measured `✗` |
| R11 | The configured `LOADER_TYPE` must have its tools installed after the update; an update touching the bootloader is mentioned | `✗`, unknown loader `!` |

## Output and exit status

- Same style as hotspotd: `✓`, `!`, `✗`, detail lines, and a `fix:` line for whatever the user can act on.
- Colour only on a terminal, never with `NO_COLOR`.
- Exit `0`: nothing blocks. `1`: willitboot could not check. `2`: at least one `✗`.
- Something that could not be read is reported as unknown, never as `✓`.

## Non-functional

- C++20, libsolv, no other runtime dependency.
- Under 2 seconds with a full Tumbleweed repository set.
- Decision logic (`checks.cpp`) does no I/O, so every check is testable without the hardware.

## Out of scope for 0.1

- Running or wrapping the update.
- Arch and other rolling distributions (next, after Tumbleweed is proven).
- Proprietary NVIDIA modules compiled at install time: detected and reported as `!`, not judged.
