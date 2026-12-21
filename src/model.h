// The facts the checks work on. Filled by update.cpp and system.cpp, judged by checks.cpp.
#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

struct Package {
    std::string name, evr, arch;
    // Only filled for kernels and kernel module packages, as "ksym(flavor:symbol) = hash".
    std::set<std::string> ksym_provides, ksym_requires;
};

struct Change {
    enum Kind { Install, Upgrade, Downgrade, Replace, Erase } kind;
    std::string name, from, to;
};

// What `zypper dup` would do.
struct Update {
    std::vector<Package> before, after;
    std::vector<Change> changes;
    std::vector<std::string> problems;
    std::vector<std::string> repos_without_cache;
    std::vector<std::string> unsupported_locks;
    uint64_t download_bytes = 0;
    int64_t installed_growth_bytes = 0;
};

struct Space {
    std::string path;
    uint64_t free = 0, used = 0;
};

struct DkmsModule {
    std::string name, version;
    std::set<std::string> built_for;  // kernel releases, as in uname -r
};

struct System {
    std::string running_kernel;
    std::string root_fstype;
    bool root_read_only = false;
    bool snapper_root_config = false;
    std::string loader_type;  // LOADER_TYPE, empty when unknown
    std::optional<Space> root_space;
    std::optional<Space> boot_space;  // only when kernels live on their own partition
    std::optional<uint64_t> boot_entry_bytes;  // largest kernel + initrd, when readable
    std::vector<DkmsModule> dkms;
    bool dkms_service_enabled = false;
    std::optional<double> metadata_age_days;
    bool rpmdb_newer_than_cache = false;
};
