// The facts the checks work on. A backend (zypp.cpp or alpm.cpp) fills Update, system.cpp fills
// System, checks.cpp judges. Everything here is distribution-neutral.
#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

struct Package {
    std::string name, evr, arch;

    // Kernel images: a flavor groups versions of the same kernel, release is `uname -r`.
    std::string kernel_flavor = {}, kernel_release = {};
    // Prebuilt kernel modules: the flavor they are for and the release they were built for,
    // which stays empty when the backend can only say that it is not the current one.
    std::string module_flavor = {}, module_release = {};
    bool compiled_at_install = false;
    bool release_from_dates = false;  // module_release was concluded from build dates
    // Headers for building modules: the kernel release they belong to.
    std::string headers_release = {};
    // NVIDIA driver version, for kernel modules and for the userspace that must match them.
    std::string nvidia_driver = {};
    // Symbol versions, where packages carry them: "ksym(flavor:symbol) = hash".
    std::set<std::string> ksym_provides = {}, ksym_requires = {};
};

struct Change {
    enum Kind { Install, Upgrade, Downgrade, Replace, Erase } kind;
    std::string name, from, to;
};

// What the package manager would do.
struct Update {
    std::vector<Package> before, after;
    std::vector<Change> changes;
    std::vector<std::string> problems;
    bool simulated = true;  // false: the solver gave up, `after` is still the old system
    std::vector<std::string> repos_without_cache;
    std::vector<std::string> unsupported_locks;
    std::vector<std::string> unreadable;  // configuration files
    uint64_t download_bytes = 0;
    int64_t installed_growth_bytes = 0;
    std::optional<double> metadata_age_days;  // of the oldest repository
    std::string oldest_repo;                  // when they are refreshed one by one
    bool installed_cache_outdated = false;
};

// How the package manager behaves and which commands to suggest.
struct Platform {
    std::string update_command;
    std::string refresh;         // makes the metadata current
    std::string reload;          // makes the cached list of installed packages current
    std::string hold;            // how to keep packages back, "%" is their names; empty: do not
    std::string install;         // command prefix
    std::string free_space;
    std::string problem_advice;
    std::vector<std::string> snapshot_packages;  // any of them snapshots before an update
    bool keeps_old_kernel = false;  // a new kernel is added next to the old one
    std::string remove_old_kernels;
    bool dkms_builds_at_boot = false;  // otherwise during the update
};

struct Space {
    std::string path;
    uint64_t free = 0, used = 0;
};

struct DkmsModule {
    std::string name, version;
    std::set<std::string> built_for;  // kernel releases
};

struct System {
    std::string running_kernel;
    std::string root_fstype;
    bool root_read_only = false;
    bool snapper_root_config = false;
    std::string loader;  // grub2-bls, systemd-boot, grub2-efi, grub2, grub; empty when unknown
    std::optional<Space> root_space;
    std::optional<Space> boot_space;  // only when kernels live on their own partition
    std::string unreadable_boot;      // mounted, but its free space cannot be read
    std::optional<uint64_t> boot_entry_bytes;  // largest kernel + initrd, when readable
    std::vector<std::string> unmounted_boot;   // in fstab but not mounted
    std::vector<DkmsModule> dkms;
    std::vector<std::string> dkms_without_source;
    bool dkms_service_enabled = false;
};
