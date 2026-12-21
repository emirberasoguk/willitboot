#include "system.h"

#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>

#include <algorithm>
#include <ctime>
#include <fstream>
#include <map>
#include <sstream>

namespace fs = std::filesystem;

namespace {

struct Mount {
    std::string type, options;
};

std::map<std::string, Mount> read_mounts(const fs::path& root) {
    std::map<std::string, Mount> mounts;
    std::ifstream in(root / "proc/self/mounts");
    for (std::string line; std::getline(in, line);) {
        std::istringstream fields(line);
        std::string device, point;
        Mount m;
        if (fields >> device >> point >> m.type >> m.options && m.type != "autofs") mounts[point] = m;
    }
    return mounts;
}

std::optional<Space> space_of(const fs::path& root, const std::string& point) {
    struct statvfs v{};
    if (statvfs((root / point.substr(1)).c_str(), &v) != 0) return {};
    return Space{point, uint64_t(v.f_bavail) * v.f_frsize, uint64_t(v.f_blocks - v.f_bfree) * v.f_frsize};
}

std::string read_loader_type(const fs::path& root) {
    std::ifstream in(root / "etc/sysconfig/bootloader");
    std::string type;
    for (std::string line; std::getline(in, line);)
        if (line.starts_with("LOADER_TYPE=")) {
            type = line.substr(12);
            std::erase_if(type, [](char c) { return c == '"' || c == '\'' || c == ' '; });
        }
    return type;
}

std::optional<time_t> mtime(const fs::path& file) {
    struct stat st{};
    if (stat(file.c_str(), &st) != 0) return {};
    return st.st_mtime;
}

// Largest kernel plus largest initrd below the boot partition. The ESP needs root to list.
std::optional<uint64_t> largest_entry(const fs::path& dir) {
    uint64_t kernel = 0, initrd = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code file_error;
        if (!it->is_regular_file(file_error)) continue;
        const std::string name = it->path().filename();
        const uint64_t size = it->file_size(file_error);
        if (file_error) continue;
        if (name.starts_with("linux") || name.starts_with("vmlinuz")) kernel = std::max(kernel, size);
        if (name.starts_with("initrd")) initrd = std::max(initrd, size);
    }
    if (!kernel || !initrd) return {};
    return kernel + initrd;
}

std::vector<DkmsModule> read_dkms(const fs::path& root) {
    std::vector<DkmsModule> out;
    std::error_code ec;
    for (const auto& module : fs::directory_iterator(root / "var/lib/dkms", ec)) {
        if (!module.is_directory()) continue;
        std::error_code ec2;
        for (const auto& version : fs::directory_iterator(module.path(), ec2)) {
            // Next to the versions there are "kernel-..." links to the built ones.
            if (version.is_symlink() || !version.is_directory() || !fs::exists(version.path() / "source")) continue;
            DkmsModule m{module.path().filename(), version.path().filename(), {}};
            std::error_code ec3;
            for (const auto& kernel : fs::directory_iterator(version.path(), ec3))
                if (!kernel.is_symlink() && kernel.is_directory() && kernel.path().filename() != "build")
                    m.built_for.insert(kernel.path().filename());
            out.push_back(m);
        }
    }
    return out;
}

}  // namespace

System read_system(const fs::path& root) {
    System s;
    utsname host{};
    if (uname(&host) == 0) s.running_kernel = host.release;

    const auto mounts = read_mounts(root);
    if (const auto it = mounts.find("/"); it != mounts.end()) {
        s.root_fstype = it->second.type;
        s.root_read_only = ("," + it->second.options + ",").find(",ro,") != std::string::npos;
    }
    s.root_space = space_of(root, "/");
    s.snapper_root_config = fs::exists(root / "etc/snapper/configs/root");

    s.loader_type = read_loader_type(root);
    const bool bls = s.loader_type == "grub2-bls" || s.loader_type == "systemd-boot";
    for (const char* point : {"/boot/efi", "/efi", "/boot"}) {
        const auto it = mounts.find(point);
        if (it == mounts.end() || (it->second.type == "vfat") != bls) continue;
        s.boot_space = space_of(root, point);
        s.boot_entry_bytes = largest_entry(root / std::string(point).substr(1));
        break;
    }

    s.dkms = read_dkms(root);
    s.dkms_service_enabled =
        fs::is_symlink(fs::symlink_status(root / "etc/systemd/system/multi-user.target.wants/dkms.service"));

    // zypp touches repomd.xml whenever it checks a repository, even if nothing changed.
    std::error_code ec;
    std::optional<time_t> checked;
    for (const auto& repo : fs::directory_iterator(root / "var/cache/zypp/raw", ec))
        if (const auto t = mtime(repo.path() / "repodata/repomd.xml")) checked = std::max(checked.value_or(0), *t);
    if (checked) s.metadata_age_days = std::difftime(std::time(nullptr), *checked) / 86400;

    const auto cached = mtime(root / "var/cache/zypp/solv/@System/solv");
    for (const char* db : {"Packages.db", "rpmdb.sqlite"})
        if (const auto t = mtime(root / "usr/lib/sysimage/rpm" / db); t && cached && *t > *cached + 60)
            s.rpmdb_newer_than_cache = true;
    return s;
}
