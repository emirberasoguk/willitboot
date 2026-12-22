#include "checks.h"

#include <algorithm>
#include <cstdio>
#include <map>

namespace {

using Findings = std::vector<Finding>;
using Kernels = std::vector<const Package*>;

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
        if (p.name == name && (!best || compare_versions(p.evr, best->evr) > 0)) best = &p;
    return best;
}

bool is_nvidia_module(const Package& p) { return !p.module_flavor.empty() && p.name.find("nvidia") != p.name.npos; }

// The part of GRUB package names that stands for the processor.
std::string grub_efi(const std::vector<Package>& packages) {
    const bool arm = std::any_of(packages.begin(), packages.end(), [](const Package& p) { return p.arch == "aarch64"; });
    return arm ? "grub2-arm64-efi" : "grub2-x86_64-efi";
}

std::string hold(const Platform& platform, const std::vector<std::string>& names) {
    std::string command = platform.hold;
    if (command.empty()) return "do not update yet, check again when the repositories have moved on";
    return command.replace(command.find('%'), 1, join(names, " "));
}

bool module_fits(const Package& module, const Package& kernel, const std::set<std::string>& module_symbols) {
    if (module.module_release == kernel.kernel_release) return true;
    if (module.ksym_requires.empty()) return false;
    return std::all_of(module.ksym_requires.begin(), module.ksym_requires.end(), [&](const auto& s) {
        return kernel.ksym_provides.contains(s) || module_symbols.contains(s);
    });
}

void check_simulation(const Update& u, const Platform& pf, Findings& out) {  // R2, R3
    if (!u.repos_without_cache.empty())
        out.push_back({Status::Unknown, "Repositories without cached metadata: " + join(u.repos_without_cache),
                       "The simulation does not see their packages, so the real update may differ.", pf.refresh});
    if (!u.unreadable.empty())
        out.push_back({Status::Unknown, "Cannot read " + join(u.unreadable), "The simulation ran without it.",
                       "run willitboot as root"});
    if (u.installed_cache_outdated)
        out.push_back({Status::Warn, "Installed packages changed after they were cached",
                       "The simulation starts from an old package list.", pf.reload});
    if (!u.metadata_age_days)
        out.push_back({Status::Warn, "Cannot tell how old the repository metadata is", "", pf.refresh});
    else if (*u.metadata_age_days > 3)
        out.push_back({Status::Warn,
                       "Repository metadata is " + std::to_string(int(*u.metadata_age_days)) + " days old" +
                           (u.oldest_repo.empty() ? "" : ": " + u.oldest_repo),
                       "The real update may install something newer than what was checked here.", pf.refresh});
    if (!u.unsupported_locks.empty())
        out.push_back({Status::Unknown, "Package locks not understood: " + join(u.unsupported_locks),
                       "They were ignored in the simulation."});
    if (!u.problems.empty())
        out.push_back({Status::Unknown, pf.update_command + " will stop at " + std::to_string(u.problems.size()) +
                                         " dependency problem(s)",
                       join(u.problems, "\n"), pf.problem_advice});
}

void check_modules(const Update& u, const Platform& pf, const Kernels& kernels, Findings& out) {  // R4
    std::set<std::string> symbols, names;
    for (const auto& p : u.after)
        if (!p.module_flavor.empty()) {
            names.insert(p.name);
            symbols.insert(p.ksym_provides.begin(), p.ksym_provides.end());
        }
    for (const auto& name : names) {
        const Package* latest = newest(u.after, name);
        const auto found = std::find_if(kernels.begin(), kernels.end(), [&](const Package* k) {
            return k->kernel_flavor == latest->module_flavor;
        });
        if (found == kernels.end()) {
            out.push_back({Status::Warn, name + " has no " + latest->module_flavor + " kernel to load into"});
            continue;
        }
        const Package& kernel = **found;
        if (latest->compiled_at_install) {
            out.push_back({Status::Warn, name + " is compiled during installation",
                           "willitboot cannot tell in advance whether that succeeds for " + kernel.kernel_release + ".",
                           "after the update, before rebooting: modinfo -k " + kernel.kernel_release + " nvidia"});
            continue;
        }
        const bool fits = std::any_of(u.after.begin(), u.after.end(), [&](const Package& p) {
            return p.name == name && module_fits(p, kernel, symbols);
        });
        if (fits) {
            out.push_back({Status::Ok, name + " matches kernel " + kernel.kernel_release,
                           latest->release_from_dates ? "Concluded from build dates, the repositories do not say it." : ""});
            continue;
        }
        out.push_back({Status::Fail, "No " + name + " for kernel " + kernel.kernel_release,
                       "The one that would be installed is built for " +
                           (latest->module_release.empty() ? "another kernel" : latest->module_release) +
                           ". The next boot would run without " +
                           (latest->nvidia_driver.empty() ? "this module." : "the NVIDIA driver."),
                       pf.hold.empty() ? hold(pf, {})
                                       : "wait for the matching package, or hold the kernel until it arrives: " +
                                             hold(pf, {kernel.name})});
    }
}

void check_nvidia_versions(const Update& u, const Kernels& kernels, Findings& out) {  // R5
    std::set<std::string> symbols, loaded;
    for (const auto& p : u.after)
        if (!p.module_flavor.empty()) symbols.insert(p.ksym_provides.begin(), p.ksym_provides.end());
    // Each kernel loads the newest module that fits it. R4 reports the kernels that have none.
    for (const Package* k : kernels) {
        const Package* module = nullptr;
        for (const auto& p : u.after)
            if (p.module_flavor == k->kernel_flavor && !p.nvidia_driver.empty() &&
                (p.compiled_at_install || module_fits(p, *k, symbols)) &&
                (!module || compare_versions(p.nvidia_driver, module->nvidia_driver) > 0))
                module = &p;
        if (module) loaded.insert(module->nvidia_driver);
    }
    for (const auto& driver : loaded) {
        std::vector<std::string> wrong;
        bool userspace = false;
        for (const auto& p : u.after) {
            if (!p.module_flavor.empty() || p.nvidia_driver.empty()) continue;
            userspace = true;
            if (p.nvidia_driver != driver) wrong.push_back(p.name + " " + p.nvidia_driver);
        }
        if (!userspace) return;
        if (wrong.empty())
            out.push_back({Status::Ok, "NVIDIA module and userspace are both " + driver});
        else
            out.push_back({Status::Fail, "NVIDIA userspace does not match the kernel module (" + driver + ")",
                           join(wrong) + "\nGL, CUDA and nvidia-smi refuse to start on a version mismatch.",
                           "wait until the repositories carry the same version of both"});
    }
}

void check_dkms(const Update& u, const System& s, const Platform& pf, const Kernels& kernels, Findings& out) {  // R6
    if (!s.dkms_without_source.empty())
        out.push_back({Status::Warn, "DKMS modules without their source: " + join(s.dkms_without_source),
                       "They cannot be built for a new kernel."});
    if (s.dkms.empty()) return;
    std::vector<std::string> names;
    bool nvidia = false;
    for (const auto& m : s.dkms) {
        names.push_back(m.name);
        nvidia |= m.name.find("nvidia") != m.name.npos;
    }
    for (const Package* k : kernels) {
        const std::string& release = k->kernel_release;
        const bool built = std::all_of(s.dkms.begin(), s.dkms.end(),
                                       [&](const DkmsModule& m) { return m.built_for.contains(release); });
        if (built) {
            out.push_back({Status::Ok, "DKMS modules are built for " + release, join(names)});
            continue;
        }
        const bool changes = std::none_of(u.before.begin(), u.before.end(),
                                          [&](const Package& p) { return p.kernel_release == release; });
        const bool headers = std::any_of(u.after.begin(), u.after.end(),
                                         [&](const Package& p) { return p.headers_release == release; });
        if (!headers)
            out.push_back({nvidia && changes ? Status::Fail : Status::Warn, "DKMS cannot build " + join(names) + " for " + release,
                           "Its headers will not be installed.",
                           pf.install + k->name + (pf.keeps_old_kernel ? "-devel" : "-headers")});
        else if (pf.dkms_builds_at_boot && !s.dkms_service_enabled)
            out.push_back({Status::Warn, "DKMS modules are not built for " + release + " yet",
                           join(names) + ": dkms.service is disabled, so nothing builds them at boot.",
                           "sudo systemctl enable dkms.service"});
        else
            out.push_back({Status::Ok, "DKMS can build for " + release,
                           join(names) + (pf.dkms_builds_at_boot
                                              ? ": built by dkms.service on the first boot of that kernel."
                                              : ": built during the update. Check that it says so.")});
    }
}

void check_removals(const Update& u, const Platform& pf, const Kernels& kernels, Findings& out) {  // R7
    static const std::set<std::string> critical = {"dracut", "mkinitcpio", "systemd", "shim",         "sdbootutil",
                                                   "udev",   "grub",       "grub2",   "systemd-boot", "btrfsprogs"};
    std::vector<std::string> lost;
    for (const auto& c : u.changes) {
        if (c.kind != Change::Erase || newest(u.after, c.name)) continue;
        const Package* old = newest(u.before, c.name);
        // A driver may be replaced by one with another name, such as nvidia by nvidia-open.
        const bool driver = old && is_nvidia_module(*old) &&
                            std::none_of(u.after.begin(), u.after.end(), [&](const Package& p) {
                                return is_nvidia_module(p) && p.module_flavor == old->module_flavor;
                            });
        if (critical.contains(c.name) || c.name.starts_with(grub_efi(u.before)) || driver) lost.push_back(c.name);
    }
    for (const Package* k : newest_kernels(u.before))
        if (std::none_of(kernels.begin(), kernels.end(),
                         [&](const Package* n) { return n->kernel_flavor == k->kernel_flavor; }))
            lost.push_back(k->name);
    if (!lost.empty())
        out.push_back({Status::Fail, "The update removes packages the boot needs", join(lost), hold(pf, lost)});
}

void check_rollback(const Update& u, const System& s, const Platform& pf, Findings& out) {  // R8
    if (s.root_read_only) {
        out.push_back({Status::Fail, "/ is read-only", "You are probably running inside an old snapshot.",
                       "reboot into the default boot entry, or run: sudo snapper rollback"});
        return;
    }
    const bool automatic = std::any_of(pf.snapshot_packages.begin(), pf.snapshot_packages.end(),
                                       [&](const std::string& name) { return newest(u.before, name); });
    const bool snapper = newest(u.before, "timeshift-autosnap") || s.snapper_root_config;
    if (s.root_fstype != "btrfs")
        out.push_back({Status::Warn, "No automatic rollback: / is " +
                                         (s.root_fstype.empty() ? "unknown" : s.root_fstype) + ", not btrfs",
                       "", "make a backup before updating"});
    else if (!snapper)
        out.push_back({Status::Warn, "No automatic rollback: snapper is not configured for /", "",
                       (newest(u.before, "snapper") ? "" : pf.install + "snapper && ") +
                           "sudo snapper -c root create-config /"});
    else if (!automatic)
        out.push_back({Status::Warn, "The update will not take a snapshot by itself", "",
                       pf.install + pf.snapshot_packages.front()});
    else
        out.push_back({Status::Ok, "The update takes a snapshot first"});
}

void check_space(const Update& u, const System& s, const Platform& pf, bool new_kernel, Findings& out) {  // R9, R10
    if (!s.root_space) {
        out.push_back({Status::Warn, "Cannot read free space on /"});
    } else {
        const uint64_t need = u.download_bytes + std::max<int64_t>(0, u.installed_growth_bytes);
        const std::string numbers = human(need) + " needed, " + human(s.root_space->free) + " free";
        if (need > s.root_space->free)
            out.push_back({Status::Fail, "Not enough space on /", numbers, pf.free_space});
        else
            out.push_back({Status::Ok, "Enough space on /", numbers});
    }

    if (!new_kernel) return;
    if (!s.unreadable_boot.empty()) out.push_back({Status::Warn, "Cannot read free space on " + s.unreadable_boot});
    if (!s.boot_space) return;
    const auto& boot = *s.boot_space;
    uint64_t need = 0;
    if (s.boot_entry_bytes) {
        need = *s.boot_entry_bytes;
    } else {
        size_t installed = 0;
        for (const auto& p : u.before) installed += !p.kernel_flavor.empty();
        need = installed ? boot.used / installed : 0;
    }
    const std::string numbers = "a new kernel needs about " + human(need) + ", " + human(boot.free) + " free" +
                                (s.boot_entry_bytes ? "" : " (estimate, run as root to measure)");
    // Where the new kernel overwrites the old one, too little room for both is a risk, not a certainty.
    const bool certain = s.boot_entry_bytes && pf.keeps_old_kernel;
    if (need <= boot.free)
        out.push_back({Status::Ok, "Enough space on " + boot.path, numbers});
    else
        out.push_back({certain ? Status::Fail : Status::Warn,
                       certain ? "Not enough space on " + boot.path : "Space on " + boot.path + " may run out", numbers,
                       pf.remove_old_kernels});
}

void check_bootloader(const Update& u, const System& s, const Platform& pf, Findings& out) {  // R11, R12
    for (const auto& point : s.unmounted_boot)
        out.push_back({Status::Fail, point + " is not mounted",
                       "The new kernel would be written where the boot loader does not look.", "sudo mount " + point});

    const std::string efi = grub_efi(u.after);
    const std::map<std::string, std::vector<std::string>> tools = {
        {"grub2-bls", {"sdbootutil", efi + "-bls"}}, {"grub2-efi", {efi}}, {"grub2", {"grub2"}},
        {"grub", {"grub"}},                          {"systemd-boot", {}},
    };
    const auto known = tools.find(s.loader);
    if (known == tools.end()) {
        out.push_back({Status::Warn, s.loader.empty() ? "Boot loader unknown" : "Boot loader not supported: " + s.loader,
                       "It was not checked."});
        return;
    }
    std::vector<std::string> missing, touched;
    for (const auto& name : known->second)
        if (!newest(u.after, name)) missing.push_back(name);
    for (const auto& c : u.changes)
        if (c.kind != Change::Erase && (c.name == "shim" || c.name == "sdbootutil" || c.name == "systemd-boot" ||
                                        c.name == "grub2" || c.name == "grub" || c.name.starts_with(efi)))
            touched.push_back(c.name);
    if (!missing.empty())
        out.push_back({Status::Fail, "Boot loader " + s.loader + " would lose its tools", join(missing),
                       pf.install + join(missing, " ")});
    else if (s.loader == "grub" && !touched.empty())
        out.push_back({Status::Warn, "grub is updated, but not the copy that boots this machine",
                       "The package does not reinstall it. A new configuration with an old GRUB may fail to boot.",
                       "after the update run grub-install as you did at installation, then: "
                       "sudo grub-mkconfig -o /boot/grub/grub.cfg"});
    else
        out.push_back({Status::Ok, "Boot loader " + s.loader + " keeps its tools",
                       touched.empty() ? "" : "updated: " + join(touched)});
}

}  // namespace

std::vector<const Package*> newest_kernels(const std::vector<Package>& packages) {
    std::map<std::string, const Package*> best;
    for (const auto& p : packages) {
        if (p.kernel_flavor.empty()) continue;
        const Package*& k = best[p.kernel_flavor];
        if (!k || compare_versions(p.evr, k->evr) > 0) k = &p;
    }
    std::vector<const Package*> out;
    for (const auto& [flavor, kernel] : best) out.push_back(kernel);
    return out;
}

std::vector<Finding> run_checks(const Update& u, const System& s, const Platform& pf) {
    Findings out;
    const auto kernels = newest_kernels(u.after);
    const bool new_kernel = std::any_of(u.changes.begin(), u.changes.end(), [&](const Change& c) {
        return c.kind != Change::Erase &&
               std::any_of(kernels.begin(), kernels.end(), [&](const Package* k) { return k->name == c.name; });
    });
    check_simulation(u, pf, out);
    if (!u.simulated) return out;  // the rest would judge the system as it is now
    if (kernels.empty())
        out.push_back({Status::Unknown, "No packaged kernel found", "Kernel module checks were skipped."});
    check_modules(u, pf, kernels, out);
    check_nvidia_versions(u, kernels, out);
    check_dkms(u, s, pf, kernels, out);
    check_removals(u, pf, kernels, out);
    check_rollback(u, s, pf, out);
    check_space(u, s, pf, new_kernel, out);
    check_bootloader(u, s, pf, out);
    return out;
}
