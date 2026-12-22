# willitboot: notes for AI assistants

Read-only checker that says what a system update would do to the next boot. Supported: `zypper dup`
on openSUSE Tumbleweed and `pacman -Syu` on Arch Linux. What it must do is in
[docs/REQUIREMENTS.md](docs/REQUIREMENTS.md); keep the R-ids in tests and update that file first
when behaviour changes.

## Commands

    cmake -B build -G Ninja && cmake --build build
    ctest --test-dir build --output-on-failure
    ./build/willitboot            # safe on a live system, never writes
    ./build/willitboot --list     # the simulated transaction
    tests/compare-zypper.sh      # the same transaction from the real zypper, without root
    tests/containers/run.sh      # build and test on Arch and Tumbleweed (podman)
    tests/containers/run.sh artix cachyos endeavouros manjaro

Run the comparison after any change to a backend: `compare-zypper.sh` on Tumbleweed,
`tests/containers/run.sh arch` for Arch. Unit tests cannot tell whether the simulation still
agrees with the package manager. The first container run downloads a few hundred MB.

## Layout

- `src/model.h`: the distribution-neutral facts. `Platform` holds what differs in behaviour and advice.
- `src/zypp.cpp`, `src/alpm.cpp`: backends, one per build, behind `src/backend.h`. They turn the
  package manager's cache into an `Update`. Package naming rules of a distribution stay in here.
- `src/system.cpp`: files, mounts, free space. Fills `System`.
- `src/checks.cpp`: pure functions from facts to findings. No I/O and no distribution names here.
- `src/main.cpp`: arguments and printing.

- `packaging/arch`: PKGBUILD and the script that builds it in a clean container. The version is in
  `CMakeLists.txt` and in `PKGBUILD`, change both.

## Rules

- No writes, no network, no root requirement. Root may only make an answer more exact.
- Unknown is not ok: if a fact cannot be read, report `!` and say what is missing.
- `Status::Unknown` is for a gap that could hide a `✗` (exit 1), `Status::Warn` for a known risk (exit 0).
- A `✗` must be something that really stops or cripples the next boot. False alarms make people ignore it.
- Every `fix:` is a command or action that works as printed.

## Facts that are easy to get wrong

openSUSE:

- A KMP does not depend on a kernel by name, only through `ksym(flavor:symbol) = hash`. The old
  kernel stays installed (multiversion) and keeps those satisfied, so the solver is happy to
  install a new kernel with no matching KMP. That is the failure this tool exists for.
- The KMP version holds the kernel it was built for: `580.196.11_k7.3.9_1-1.5` is driver
  580.196.11 for kernel 7.3.9-1.
- `zypper dup` keeps the vendor. Vendor equivalence comes from `/etc/zypp/vendors.d`.
- libsolv repo priority is the negated zypp priority.
- `/.snapshots`, the ESP and `/var/log/zypp` are not readable without root.

Arch:

- `nvidia-open` depends on `linux` without a version although it is built for exactly one. pacman
  is content with a module that the new kernel cannot load.
- Sync databases do not say which kernel a module was built for. Installed packages do, through
  their file list. For incoming ones the build date decides: a module belongs to the newest
  kernel package that is not younger than itself, installed or not.
- Do not suggest `--ignore linux`: the new module does not fit the old kernel either.
- The old kernel is gone after the update, there is no second one to boot.
- Never suggest `pacman -Sy` alone. `checkupdates` keeps a private fresh copy that is read instead.
- Derivatives name things their own way: CachyOS gives module packages the kernel's version, Manjaro
  has `linux618-nvidia-open` and releases ending in `-MANJARO`. So the driver version comes from the
  `nvidia*-utils=` dependency and the release ending from the installed kernel, never from names.
