# willitboot: notes for AI assistants

Read-only checker that says what a system update would do to the next boot. Only `zypper dup` on
openSUSE Tumbleweed is supported so far; keep names and wording distribution-neutral where possible. What it must do is in
[docs/REQUIREMENTS.md](docs/REQUIREMENTS.md); keep the R-ids in tests and update that file first
when behaviour changes.

## Commands

    cmake -B build -G Ninja && cmake --build build
    ctest --test-dir build --output-on-failure
    ./build/willitboot            # safe on a live system, never writes
    ./build/willitboot --list     # the simulated transaction
    tests/compare-zypper.sh      # the same transaction from the real zypper, without root

Run `compare-zypper.sh` after any change to `src/update.cpp`. Unit tests cannot tell whether the
simulation still agrees with zypper.

## Layout

- `src/update.cpp`: libsolv. Turns zypp's cache into an `Update` (before, after, problems, sizes).
- `src/system.cpp`: files, mounts, free space. Fills `System`.
- `src/checks.cpp`: pure functions from those two to findings. No I/O here.
- `src/main.cpp`: arguments and printing.

## Rules

- No writes, no network, no root requirement. Root may only make an answer more exact.
- Unknown is not ok: if a fact cannot be read, report `!` and say what is missing.
- A `✗` must be something that really stops or cripples the next boot. False alarms make people ignore it.
- Every `fix:` is a command or action that works as printed.

## Facts that are easy to get wrong

- A KMP does not depend on a kernel by name, only through `ksym(flavor:symbol) = hash`. The old
  kernel stays installed (multiversion) and keeps those satisfied, so the solver is happy to
  install a new kernel with no matching KMP. That is the failure this tool exists for.
- The KMP version holds the kernel it was built for: `580.196.11_k7.3.9_1-1.5` is driver
  580.196.11 for kernel 7.3.9-1.
- `zypper dup` keeps the vendor. Vendor equivalence comes from `/etc/zypp/vendors.d`.
- libsolv repo priority is the negated zypp priority.
- `/.snapshots`, the ESP and `/var/log/zypp` are not readable without root.
