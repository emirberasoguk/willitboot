#include "system.h"

#include <sys/statvfs.h>
#include <sys/utsname.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <sstream>

namespace fs = std::filesystem;

namespace {

struct Mount {
    std::string type, options;
};

std::map<std::string, Mount> read_mounts(const fs::path& root, std::set<std::string>& automounts) {
    std::map<std::string, Mount> mounts;
    std::ifstream in(root / "proc/self/mounts");
    for (std::string line; std::getline(in, line);) {
        std::istringstream fields(line);
        std::string device, point;
        Mount m;
        if (!(fields >> device >> point >> m.type >> m.options)) continue;
        if (m.type == "autofs")
            automounts.insert(point);
        else
            mounts[point] = m;
    }
    return mounts;
}

std::optional<Space> space_of(const fs::path& root, const std::string& point) {
    struct statvfs v{};
    if (statvfs((root / point.substr(1)).c_str(), &v) != 0) return {};
    return Space{point, uint64_t(v.f_bavail) * v.f_frsize, uint64_t(v.f_blocks - v.f_bfree) * v.f_frsize};
}

// The boot loader says who it is in an EFI variable that everyone may read (UTF-16 after a
// 4 byte header): "systemd-boot 259", "GRUB 2:2.14-1".
std::string loader_from_efi(const fs::path& root) {
    std::ifstream in(root / "sys/firmware/efi/efivars/LoaderInfo-4a67b082-0a4c-41cf-b6c7-440b29bb8c4f",
                     std::ios::binary);
    std::string raw((std::istreambuf_iterator<char>(in)), {}), text;
    for (size_t i = 4; i < raw.size(); i += 2)
        if (raw[i]) text += char(std::tolower(static_cast<unsigned char>(raw[i])));
    if (text.starts_with("systemd-boot")) return "systemd-boot";
    if (text.starts_with("grub")) return "grub";
    return "";
}

// openSUSE's setting.
std::string loader_from_sysconfig(const fs::path& root) {
    std::ifstream in(root / "etc/sysconfig/bootloader");
    std::string type;
    for (std::string line; std::getline(in, line);)
        if (line.starts_with("LOADER_TYPE=")) {
            type = line.substr(12);
            std::erase_if(type, [](char c) { return c == '"' || c == '\'' || c == ' '; });
        }
    return type;
}

// Largest kernel plus largest initrd below the boot partition. The ESP needs root to list.
std::optional<uint64_t> largest_entry(const fs::path& dir) {
    uint64_t kernel = 0, initrd = 0;
    std::error_code ec;
    fs::recursive_directory_iterator it(dir, ec);
    for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
        std::error_code file_error;
        if (it->path().filename() == "lost+found") {
            it.disable_recursion_pending();  // never readable, never holds a kernel
            continue;
        }
        if (!it->is_regular_file(file_error)) continue;
        const std::string name = it->path().filename();
        const uint64_t size = it->file_size(file_error);
        if (file_error) continue;
        if (name.starts_with("linux") || name.starts_with("vmlinuz")) kernel = std::max(kernel, size);
        if (name.starts_with("initrd") || name.starts_with("initramfs")) initrd = std::max(initrd, size);
    }
    if (ec || !kernel || !initrd) return {};  // a part of it is not a measurement
    return kernel + initrd;
}

void read_dkms(const fs::path& root, System& s) {
    std::error_code ec;
    for (const auto& module : fs::directory_iterator(root / "var/lib/dkms", ec)) {
        if (!module.is_directory()) continue;
        std::error_code ec2;
        for (const auto& version : fs::directory_iterator(module.path(), ec2)) {
            // Next to the versions there are "kernel-..." links to the built ones.
            if (version.is_symlink() || !version.is_directory()) continue;
            const fs::path source = version.path() / "source";
            if (!fs::exists(source)) {
                if (fs::is_symlink(fs::symlink_status(source))) s.dkms_without_source.push_back(module.path().filename());
                continue;
            }
            DkmsModule m{module.path().filename(), version.path().filename(), {}};
            std::error_code ec3;
            for (const auto& kernel : fs::directory_iterator(version.path(), ec3))
                if (!kernel.is_symlink() && kernel.is_directory() && kernel.path().filename() != "build")
                    m.built_for.insert(kernel.path().filename());
            s.dkms.push_back(m);
        }
    }
}

}  // namespace

System read_system(const fs::path& root) {
    System s;
    utsname host{};
    if (uname(&host) == 0) s.running_kernel = host.release;

    std::set<std::string> automounts;
    const auto mounts = read_mounts(root, automounts);
    if (const auto it = mounts.find("/"); it != mounts.end()) {
        s.root_fstype = it->second.type;
        s.root_read_only = ("," + it->second.options + ",").find(",ro,") != std::string::npos;
    }
    s.root_space = space_of(root, "/");
    s.snapper_root_config = fs::exists(root / "etc/snapper/configs/root");

    s.loader = loader_from_sysconfig(root);
    if (s.loader.empty()) s.loader = loader_from_efi(root);
    // Kernels are on the EFI partition with boot loader entries, else on /boot if that is separate.
    const bool on_esp = s.loader == "grub2-bls" || s.loader == "systemd-boot";
    for (const char* point : {"/boot", "/efi", "/boot/efi"}) {
        const auto it = mounts.find(point);
        if (it == mounts.end() || (on_esp ? it->second.type != "vfat" : std::string(point) != "/boot")) continue;
        s.boot_space = space_of(root, point);
        if (!s.boot_space) s.unreadable_boot = point;
        s.boot_entry_bytes = largest_entry(root / std::string(point).substr(1));
        break;
    }

    std::ifstream fstab(root / "etc/fstab");
    for (std::string line; std::getline(fstab, line);) {
        std::istringstream fields(line);
        std::string device, point;
        if (!(fields >> device >> point) || device.starts_with("#") || mounts.empty()) continue;
        while (point.size() > 1 && point.ends_with('/')) point.pop_back();
        if ((point == "/boot" || point == "/efi" || point == "/boot/efi") && !mounts.contains(point) &&
            !automounts.contains(point))
            s.unmounted_boot.push_back(point);
    }

    read_dkms(root, s);
    s.dkms_service_enabled =
        fs::is_symlink(fs::symlink_status(root / "etc/systemd/system/multi-user.target.wants/dkms.service"));

    return s;
}
