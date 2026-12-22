#include "checks.h"

#include <algorithm>
#include <cstdio>
#include <map>

#include "solv.h"

namespace {

using Findings = std::vector<Finding>;

int compare_evr(const std::string& a, const std::string& b) {
    static Pool* pool = [] {
        Pool* p = pool_create();
        pool_setdisttype(p, DISTTYPE_RPM);
        return p;
    }();
    return pool_evrcmp_str(pool, a.c_str(), b.c_str(), EVRCMP_COMPARE);
}

std::string human(uint64_t bytes) {
    char buf[32];
    const double mib = bytes / 1048576.0;
    if (mib >= 1024)
        std::snprintf(buf, sizeof buf, "%.1f GiB", mib / 1024);
    else
        std::snprintf(buf, sizeof buf, "%.0f MiB", mib);
    return buf;
}

std::string join(const std::vector<std::string>& items, const char* separator = ", ") {
    std::string out;
    for (const auto& item : items) out += (out.empty() ? "" : separator) + item;
    return out;
}

const Package* newest(const std::vector<Package>& packages, const std::string& name) {
    const Package* best = nullptr;
    for (const auto& p : packages)
        if (p.name == name && (!best || compare_evr(p.evr, best->evr) > 0)) best = &p;
    return best;
}

bool has_prefix(const std::vector<Package>& packages, const std::string& prefix) {
    return std::any_of(packages.begin(), packages.end(),
                       [&](const Package& p) { return p.name.starts_with(prefix); });
}

// 7.3.9-1.1 -> 7.3.9-1: the last part of the release is the rebuild count, not in uname -r.
std::string without_rebuild(const std::string& evr) {
    const auto dash = evr.find('-'), dot = evr.rfind('.');
    return dash != evr.npos && dot != evr.npos && dot > dash ? evr.substr(0, dot) : evr;
}

bool is_nvidia(const std::string& name) { return name.find("nvidia") != name.npos; }

// "nvidia-open-driver-G06-signed-kmp-default" -> "default", empty when it is not a KMP.
std::string kmp_flavor(const Package& p) {
    const auto at = p.name.rfind("-kmp-");
    if (at == p.name.npos) return "";
    const std::string flavor = p.name.substr(at + 5);
    return flavor == "meta" ? "" : flavor;
}

// 580.196.11_k7.3.9_1-1.5 -> {580.196.11, 7.3.9-1}
std::pair<std::string, std::string> kmp_version(const std::string& evr) {
    const std::string version = evr.substr(0, evr.rfind('-'));
    const auto at = version.find("_k");
    if (at == version.npos) return {version, ""};
    std::string kernel = version.substr(at + 2);
    std::replace(kernel.begin(), kernel.end(), '_', '-');
    return {version.substr(0, at), kernel};
}

bool kmp_fits(const Package& kmp, const Kernel& kernel, const std::set<std::string>& kmp_symbols) {
    if (kmp_version(kmp.evr).second == without_rebuild(kernel.package->evr)) return true;
    if (kmp.ksym_requires.empty()) return false;
    return std::all_of(kmp.ksym_requires.begin(), kmp.ksym_requires.end(), [&](const auto& s) {
        return kernel.package->ksym_provides.contains(s) || kmp_symbols.contains(s);
    });
}

// The non-signed NVIDIA packages compile their module on this machine at install time, so the
// kernel in their version says nothing about whether it will work.
bool built_at_install(const std::string& name) {
    return is_nvidia(name) && name.find("-signed-") == name.npos;
}

void check_simulation(const Update& u, const System& s, Findings& out) {  // R2, R3
    if (!u.repos_without_cache.empty())
        out.push_back({Status::Warn, "Repositories without cached metadata: " + join(u.repos_without_cache),
                       "The simulation does not see their packages, so the result may differ from zypper's.",
                       "sudo zypper refresh"});
    if (s.rpmdb_newer_than_cache)
        out.push_back({Status::Warn, "Installed packages changed after zypp cached them",
                       "The simulation starts from an old package list.", "sudo zypper list-updates"});
    if (!s.metadata_age_days)
        out.push_back({Status::Warn, "Cannot tell how old the repository metadata is", "", "sudo zypper refresh"});
    else if (*s.metadata_age_days > 3)
        out.push_back({Status::Warn,
                       "Repository metadata is " + std::to_string(int(*s.metadata_age_days)) + " days old",
                       "zypper dup refreshes first, so it may install something newer than what was checked here.",
                       "sudo zypper refresh"});
    if (!u.unsupported_locks.empty())
        out.push_back({Status::Warn, "Package locks not understood: " + join(u.unsupported_locks),
                       "They were ignored in the simulation."});
    if (!u.problems.empty())
        out.push_back({Status::Warn, "zypper will stop and ask about " + std::to_string(u.problems.size()) +
                                         " dependency problem(s)",
                       join(u.problems, "\n"),
                       "never pick 'break ... by ignoring some of its dependencies'"});
}

void check_modules(const Update& u, const std::vector<Kernel>& kernels, Findings& out) {  // R4
    std::set<std::string> kmp_symbols;
    std::set<std::string> names;
    for (const auto& p : u.after)
        if (!kmp_flavor(p).empty()) {
            names.insert(p.name);
            kmp_symbols.insert(p.ksym_provides.begin(), p.ksym_provides.end());
        }
    for (const auto& name : names) {
        const Package* latest = newest(u.after, name);
        const auto flavor = kmp_flavor(*latest);
        const auto kernel = std::find_if(kernels.begin(), kernels.end(),
                                         [&](const Kernel& k) { return k.flavor == flavor; });
        if (kernel == kernels.end()) {
            out.push_back({Status::Warn, name + " has no kernel-" + flavor + " to load into"});
            continue;
        }
        if (built_at_install(name)) {
            out.push_back({Status::Warn, name + " is compiled during installation",
                           "willitboot cannot tell in advance whether that succeeds for " + kernel->release + ".",
                           "after the update, before rebooting: modinfo -k " + kernel->release + " nvidia"});
            continue;
        }
        const bool fits = std::any_of(u.after.begin(), u.after.end(), [&](const Package& p) {
            return p.name == name && kmp_fits(p, *kernel, kmp_symbols);
        });
        if (fits) {
            out.push_back({Status::Ok, name + " matches kernel " + kernel->release});
            continue;
        }
        const auto built_for = kmp_version(latest->evr).second;
        out.push_back({Status::Fail, "No " + name + " for kernel " + kernel->release,
                       "The newest one is built for " + (built_for.empty() ? "another kernel" : built_for) +
                           ". The next boot would run without " +
                           (is_nvidia(name) ? "the NVIDIA driver." : "this module."),
                       "wait for the matching package, or hold the kernel until it arrives: "
                       "sudo zypper addlock " + kernel->package->name});
    }
}

void check_nvidia_versions(const Update& u, Findings& out) {  // R5
    const Package* kmp = nullptr;
    for (const auto& p : u.after)
        if (is_nvidia(p.name) && !kmp_flavor(p).empty() && (!kmp || compare_evr(p.evr, kmp->evr) > 0)) kmp = &p;

    static const char* const parts[] = {"nvidia-gl-G",    "nvidia-compute-G",       "nvidia-common-G",
                                        "nvidia-video-G", "nvidia-compute-utils-G", "libnvidia-gpucomp-G"};
    std::vector<std::string> wrong;
    bool userspace = false;
    const std::string driver = kmp ? kmp_version(kmp->evr).first : "";
    for (const auto& p : u.after) {
        if (std::none_of(std::begin(parts), std::end(parts), [&](auto x) { return p.name.starts_with(x); })) continue;
        userspace = true;
        const std::string version = p.evr.substr(0, p.evr.rfind('-'));
        if (kmp && version != driver) wrong.push_back(p.name + " " + version);
    }
    if (!userspace || !kmp) return;
    if (wrong.empty())
        out.push_back({Status::Ok, "NVIDIA module and userspace are both " + driver});
    else
        out.push_back({Status::Fail, "NVIDIA userspace does not match the kernel module (" + driver + ")",
                       join(wrong) + "\nGL, CUDA and nvidia-smi refuse to start on a version mismatch.",
                       "wait until both repositories carry the same driver version"});
}

void check_dkms(const Update& u, const System& s, const std::vector<Kernel>& kernels, Findings& out) {  // R6
    if (s.dkms.empty()) return;
    std::vector<std::string> names;
    bool nvidia = false;
    for (const auto& m : s.dkms) {
        names.push_back(m.name);
        nvidia |= is_nvidia(m.name);
    }
    for (const auto& k : kernels) {
        const bool built = std::all_of(s.dkms.begin(), s.dkms.end(),
                                       [&](const DkmsModule& m) { return m.built_for.contains(k.release); });
        if (built) {
            out.push_back({Status::Ok, "DKMS modules are built for " + k.release, join(names)});
            continue;
        }
        const std::string devel = "kernel-" + k.flavor + "-devel";
        const bool headers = std::any_of(u.after.begin(), u.after.end(), [&](const Package& p) {
            return p.name == devel && without_rebuild(p.evr) == without_rebuild(k.package->evr);
        });
        if (!headers)
            out.push_back({nvidia ? Status::Fail : Status::Warn,
                           "DKMS cannot build " + join(names) + " for " + k.release,
                           "Its headers will not be installed.", "sudo zypper install " + devel});
        else if (!s.dkms_service_enabled)
            out.push_back({Status::Warn, "DKMS modules are not built for " + k.release + " yet",
                           join(names) + ": dkms.service is disabled, so nothing builds them at boot.",
                           "sudo systemctl enable dkms.service"});
        else
            out.push_back({Status::Ok, "DKMS can build for " + k.release,
                           join(names) + ": built by dkms.service on the first boot of that kernel."});
    }
}

void check_removals(const Update& u, const std::vector<Kernel>& kernels, Findings& out) {  // R7
    static const std::set<std::string> critical = {"dracut",  "systemd",      "shim",  "sdbootutil", "udev",
                                                   "grub2",   "systemd-boot", "btrfsprogs"};
    std::vector<std::string> lost;
    for (const auto& c : u.changes)
        if (c.kind == Change::Erase && !newest(u.after, c.name) &&
            (critical.contains(c.name) || c.name.starts_with("grub2-x86_64-efi") ||
             (is_nvidia(c.name) && !kmp_flavor({c.name, c.from, "", {}, {}}).empty())))
            lost.push_back(c.name);
    for (const auto& k : newest_kernels(u.before))
        if (std::none_of(kernels.begin(), kernels.end(), [&](const Kernel& n) { return n.flavor == k.flavor; }))
            lost.push_back(k.package->name);
    if (!lost.empty())
        out.push_back({Status::Fail, "The update removes packages the boot needs", join(lost),
                       "sudo zypper addlock " + join(lost, " ")});
}

void check_rollback(const Update& u, const System& s, Findings& out) {  // R8
    if (s.root_read_only) {
        out.push_back({Status::Fail, "/ is read-only",
                       "You are probably running inside an old snapshot.",
                       "reboot into the default boot entry, or run: sudo snapper rollback"});
        return;
    }
    if (s.root_fstype != "btrfs")
        out.push_back({Status::Warn, "No automatic rollback: / is " +
                                         (s.root_fstype.empty() ? "unknown" : s.root_fstype) + ", not btrfs",
                       "", "make a backup before updating"});
    else if (!s.snapper_root_config)
        out.push_back({Status::Warn, "No automatic rollback: snapper is not configured for /", "",
                       "sudo snapper -c root create-config /"});
    else if (!newest(u.before, "snapper-zypp-plugin"))
        out.push_back({Status::Warn, "zypper will not take a snapshot by itself", "",
                       "sudo zypper install snapper-zypp-plugin"});
    else
        out.push_back({Status::Ok, "zypper takes a snapshot before the update"});
}

void check_space(const Update& u, const System& s, bool new_kernel, Findings& out) {  // R9, R10
    if (!s.root_space) {
        out.push_back({Status::Warn, "Cannot read free space on /"});
    } else {
        const uint64_t need = u.download_bytes + std::max<int64_t>(0, u.installed_growth_bytes);
        const std::string numbers = human(need) + " needed, " + human(s.root_space->free) + " free";
        if (need > s.root_space->free)
            out.push_back({Status::Fail, "Not enough space on /", numbers,
                           "sudo zypper clean, then delete old snapshots: sudo snapper list"});
        else
            out.push_back({Status::Ok, "Enough space on /", numbers});
    }

    if (!s.boot_space || !new_kernel) return;
    const auto& boot = *s.boot_space;
    uint64_t need = 0;
    if (s.boot_entry_bytes) {
        need = *s.boot_entry_bytes;
    } else {
        size_t installed = 0;
        for (const auto& p : u.before) installed += p.name.starts_with("kernel-") && !p.ksym_provides.empty();
        need = installed ? boot.used / installed : 0;
    }
    const std::string numbers = "a new kernel needs about " + human(need) + ", " + human(boot.free) + " free" +
                                (s.boot_entry_bytes ? "" : " (estimate, run as root to measure)");
    if (need <= boot.free)
        out.push_back({Status::Ok, "Enough space on " + boot.path, numbers});
    else
        out.push_back({s.boot_entry_bytes ? Status::Fail : Status::Warn,
                       (s.boot_entry_bytes ? "Not enough space on " : "Space on ") + boot.path +
                           (s.boot_entry_bytes ? "" : " may run out"),
                       numbers, "remove old kernels first: sudo zypper purge-kernels"});
}

void check_bootloader(const Update& u, const System& s, Findings& out) {  // R11
    static const std::map<std::string, std::vector<std::string>> tools = {
        {"grub2-bls", {"sdbootutil", "grub2-"}},
        {"systemd-boot", {"sdbootutil", "systemd-boot"}},
        {"grub2-efi", {"grub2-"}},
        {"grub2", {"grub2"}},
    };
    const auto known = tools.find(s.loader_type);
    if (known == tools.end()) {
        out.push_back({Status::Warn, s.loader_type.empty() ? "Bootloader unknown"
                                                           : "Bootloader not supported: " + s.loader_type,
                       "LOADER_TYPE in /etc/sysconfig/bootloader"});
        return;
    }
    std::vector<std::string> missing, touched;
    for (const auto& prefix : known->second)
        if (!has_prefix(u.after, prefix)) missing.push_back(prefix);
    for (const auto& c : u.changes)
        if (c.kind != Change::Erase && (c.name == "shim" || c.name == "sdbootutil" || c.name == "systemd-boot" ||
                                        c.name == "grub2" || c.name.starts_with("grub2-x86_64-efi")))
            touched.push_back(c.name);
    if (!missing.empty())
        out.push_back({Status::Fail, "Bootloader " + s.loader_type + " would lose its tools", join(missing),
                       "sudo zypper install " + join(missing, " ")});
    else
        out.push_back({Status::Ok, "Bootloader " + s.loader_type + " keeps its tools",
                       touched.empty() ? "" : "updated: " + join(touched)});
}

}  // namespace

std::vector<Kernel> newest_kernels(const std::vector<Package>& packages) {
    std::map<std::string, Kernel> best;
    for (const auto& p : packages) {
        if (!p.name.starts_with("kernel-") || p.ksym_provides.empty()) continue;
        const std::string& symbol = *p.ksym_provides.begin();  // ksym(default:name) = hash
        const std::string flavor = symbol.substr(5, symbol.find(':') - 5);
        const auto it = best.find(flavor);
        if (it == best.end() || compare_evr(p.evr, it->second.package->evr) > 0)
            best[flavor] = {flavor, without_rebuild(p.evr) + "-" + flavor, &p};
    }
    std::vector<Kernel> out;
    for (auto& [flavor, kernel] : best) out.push_back(kernel);
    return out;
}

std::vector<Finding> run_checks(const Update& u, const System& s) {
    Findings out;
    const auto kernels = newest_kernels(u.after);
    const bool new_kernel = std::any_of(u.changes.begin(), u.changes.end(), [&](const Change& c) {
        return c.kind != Change::Erase && std::any_of(kernels.begin(), kernels.end(), [&](const Kernel& k) {
            return k.package->name == c.name;
        });
    });
    check_simulation(u, s, out);
    if (kernels.empty())
        out.push_back({Status::Warn, "No packaged kernel found", "Kernel module checks were skipped."});
    check_modules(u, kernels, out);
    check_nvidia_versions(u, out);
    check_dkms(u, s, kernels, out);
    check_removals(u, kernels, out);
    check_rollback(u, s, out);
    check_space(u, s, new_kernel, out);
    check_bootloader(u, s, out);
    return out;
}
