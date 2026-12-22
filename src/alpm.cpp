// Arch Linux: simulates `pacman -Syu` with libalpm.
#include <alpm.h>
#include <glob.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>

#include "backend.h"

namespace fs = std::filesystem;

namespace {

std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == s.npos ? "" : s.substr(a, b - a + 1);
}

std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> out;
    for (size_t at = 0; (at = s.find_first_not_of(" \t", at)) != s.npos;) {
        const size_t end = std::min(s.find_first_of(" \t", at), s.size());
        out.push_back(s.substr(at, end - at));
        at = end;
    }
    return out;
}

struct Config {
    std::vector<std::string> repos, ignored_packages, ignored_groups, architectures;
    std::map<std::string, int> usage;  // only repositories that limit it
    fs::path dbpath = "var/lib/pacman";
};

void read_config(const fs::path& root, const fs::path& file, Config& config, std::string& section, int depth = 0) {
    std::ifstream in(file);
    if (!in) throw std::runtime_error("cannot read " + file.string());
    for (std::string line; std::getline(in, line);) {
        line = trim(line);
        if (line.starts_with("[") && line.ends_with("]")) {
            section = line.substr(1, line.size() - 2);
            if (section != "options") config.repos.push_back(section);
            continue;
        }
        const auto eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == line.npos) continue;
        const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
        const auto add = [&](std::vector<std::string>& to) {
            for (const auto& w : words(value)) to.push_back(w);
        };
        if (key == "Include" && depth < 10) {
            glob_t found{};
            std::vector<std::string> files;
            const std::string pattern = (root / fs::path(value).relative_path()).string();
            if (glob(pattern.c_str(), 0, nullptr, &found) == 0)
                files.assign(found.gl_pathv, found.gl_pathv + found.gl_pathc);
            globfree(&found);
            for (const auto& included : files) read_config(root, included, config, section, depth + 1);
        } else if (section == "options") {
            if (key == "IgnorePkg") add(config.ignored_packages);
            if (key == "IgnoreGroup") add(config.ignored_groups);
            if (key == "Architecture") add(config.architectures);
            if (key == "DBPath") config.dbpath = fs::path(value).relative_path();
        } else if (key == "Usage") {
            static const std::map<std::string, int> names = {{"Sync", ALPM_DB_USAGE_SYNC},
                                                             {"Search", ALPM_DB_USAGE_SEARCH},
                                                             {"Install", ALPM_DB_USAGE_INSTALL},
                                                             {"Upgrade", ALPM_DB_USAGE_UPGRADE},
                                                             {"All", ALPM_DB_USAGE_ALL}};
            for (const auto& w : words(value))
                if (const auto it = names.find(w); it != names.end()) config.usage[section] |= it->second;
        }
    }
}

std::optional<time_t> newest_database(const fs::path& dbpath) {
    std::optional<time_t> newest;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dbpath / "sync", ec)) {
        struct stat st{};
        if (entry.path().extension() == ".db" && stat(entry.path().c_str(), &st) == 0)
            newest = std::max(newest.value_or(0), st.st_mtime);
    }
    return newest;
}

// `checkupdates` keeps its own fresh copy of the databases, so nobody has to run the risky
// `pacman -Sy`. Used only when it belongs to this user: /tmp is open to everyone.
fs::path choose_dbpath(const fs::path& root, const fs::path& configured) {
    const fs::path system = root / configured;
    if (root != "/") return system;
    fs::path copy;
    if (const char* set = std::getenv("CHECKUPDATES_DB")) {
        copy = set;
    } else {
        const char* tmp = std::getenv("TMPDIR");
        copy = fs::path(tmp ? tmp : "/tmp") / ("checkup-db-" + std::to_string(getuid()));
    }
    struct stat st{};
    if (lstat(copy.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) return system;
    std::error_code ec;
    if (!fs::equivalent(copy / "local", system / "local", ec)) return system;
    return newest_database(copy) > newest_database(system) ? copy : system;
}

std::string kernel_directory(alpm_pkg_t* pkg) {
    // "usr/lib/modules/7.3.9-arch1-1/vmlinuz" -> "7.3.9-arch1-1"
    static const std::string prefix = "usr/lib/modules/";
    const alpm_filelist_t* files = alpm_pkg_get_files(pkg);
    for (size_t i = 0; files && i < files->count; i++) {
        const std::string name = files->files[i].name;
        if (name.starts_with(prefix) && name.size() > prefix.size())
            return name.substr(prefix.size(), name.find('/', prefix.size()) - prefix.size());
    }
    return "";
}

bool owns_kernel_image(alpm_pkg_t* pkg, const std::string& release) {
    return !release.empty() &&
           alpm_filelist_contains(alpm_pkg_get_files(pkg), ("usr/lib/modules/" + release + "/vmlinuz").c_str());
}

// 1:7.3.9.arch1-1 -> 7.3.9-arch1-1, and as the kernel always has three numbers, 6.18.arch1-1 -> 6.18.0-arch1-1
std::string version_in_release(std::string version) {
    version.erase(0, version.find(':') + 1);
    const size_t end = std::min(version.find_first_not_of("0123456789."), version.size());
    std::string numbers = version.substr(0, end), rest = version.substr(end);
    if (numbers.ends_with('.')) numbers.pop_back();
    if (std::count(numbers.begin(), numbers.end(), '.') == 1) numbers += ".0";
    return numbers + (rest.empty() || rest[0] == '-' ? "" : "-") + rest;
}

// Distributions add their own ending to the version: "-lts", "-zen", "-cachyos", "-MANJARO".
// The installed kernel shows which, so the release of the next one can be told in advance.
std::string next_release(const std::string& installed_version, const std::string& installed_release,
                         const std::string& new_version) {
    const std::string base = version_in_release(installed_version);
    const std::string ending = installed_release.starts_with(base) ? installed_release.substr(base.size()) : "";
    return version_in_release(new_version) + ending;
}

std::string version_only(const std::string& version) {
    const auto epoch = version.find(':');
    const std::string rest = epoch == version.npos ? version : version.substr(epoch + 1);
    return rest.substr(0, rest.rfind('-'));
}

// nvidia-utils, or nvidia-470xx-utils for older cards.
bool is_nvidia_userspace(const std::string& name) { return name.starts_with("nvidia") && name.ends_with("-utils"); }

// The driver version of a module package, from the userspace it asks for. Its own version may be
// the kernel's instead, as on CachyOS.
std::string required_driver(alpm_pkg_t* module) {
    for (alpm_list_t* d = alpm_pkg_get_depends(module); d; d = d->next) {
        const auto* dep = static_cast<alpm_depend_t*>(d->data);
        if (is_nvidia_userspace(dep->name) && dep->mod == ALPM_DEP_MOD_EQ && dep->version)
            return version_only(std::string(dep->version) + "-0");
    }
    return "";
}

struct Analysis {
    std::map<std::string, std::string> kernels;         // package name -> installed release
    std::map<std::string, std::string> kernel_versions; // package name -> installed version
    std::map<std::string, std::string> module_kernels;  // module package -> kernel package
    std::map<std::string, std::string> module_releases; // module package -> installed release

    std::string release(const std::string& kernel, const std::string& version) const {
        const std::string &known = kernels.at(kernel), &installed = kernel_versions.at(kernel);
        return version == installed ? known : next_release(installed, known, version);
    }
};

Analysis analyse_installed(alpm_handle_t* handle) {
    Analysis a;
    alpm_list_t* installed = alpm_db_get_pkgcache(alpm_get_localdb(handle));
    std::map<std::string, alpm_pkg_t*> with_modules;
    for (alpm_list_t* i = installed; i; i = i->next) {
        auto* pkg = static_cast<alpm_pkg_t*>(i->data);
        const std::string release = kernel_directory(pkg), name = alpm_pkg_get_name(pkg);
        if (release.empty()) continue;
        if (owns_kernel_image(pkg, release)) {
            a.kernels[name] = release;
            a.kernel_versions[name] = alpm_pkg_get_version(pkg);
        } else if (!name.ends_with("-headers"))
            with_modules[name] = pkg;
    }
    for (const auto& [name, pkg] : with_modules) {
        const std::string release = kernel_directory(pkg);
        std::string kernel;
        for (alpm_list_t* d = alpm_pkg_get_depends(pkg); d; d = d->next)
            if (const std::string dep = static_cast<alpm_depend_t*>(d->data)->name; a.kernels.contains(dep)) kernel = dep;
        for (const auto& [k, r] : a.kernels)
            if (kernel.empty() && r == release) kernel = k;
        // Without a kernel the release stands in, so that the report can name what is missing.
        a.module_kernels[name] = kernel.empty() ? release : kernel;
        a.module_releases[name] = release;
    }
    return a;
}

// Databases do not say which kernel a module was built for. Build dates do: a module is rebuilt
// after its kernel, so it belongs to the newest kernel package that is not younger than itself.
// The repository's kernel counts even when IgnorePkg keeps it from being installed.
std::string release_by_build_date(alpm_handle_t* handle, alpm_pkg_t* module, const std::string& kernel,
                                  const Analysis& a) {
    if (!a.kernels.contains(kernel)) return "";
    const auto built = alpm_pkg_get_builddate(module);
    alpm_pkg_t* installed = alpm_db_get_pkg(alpm_get_localdb(handle), kernel.c_str());
    for (alpm_list_t* db = alpm_get_syncdbs(handle); db; db = db->next) {
        alpm_pkg_t* offered = alpm_db_get_pkg(static_cast<alpm_db_t*>(db->data), kernel.c_str());
        if (!offered) continue;
        if (std::string(alpm_pkg_get_version(offered)) == alpm_pkg_get_version(installed)) break;
        if (built >= alpm_pkg_get_builddate(offered)) return a.release(kernel, alpm_pkg_get_version(offered));
        break;  // the first repository that has the kernel is the one pacman uses
    }
    return built >= alpm_pkg_get_builddate(installed) ? a.kernels.at(kernel) : "";
}

// The kernel a package's modules are for. Of a package that was not installed before there is no
// file list, but it says which one it replaces or which kernel it wants.
std::string kernel_of_module(alpm_pkg_t* pkg, const Analysis& a, bool known) {
    const std::string name = alpm_pkg_get_name(pkg);
    if (const auto m = a.module_kernels.find(name); m != a.module_kernels.end()) return m->second;
    if (known) return "";
    bool module = name.find("nvidia") != name.npos;
    for (alpm_list_t* r = alpm_pkg_get_replaces(pkg); r; r = r->next)
        module |= a.module_kernels.contains(static_cast<alpm_depend_t*>(r->data)->name);
    for (alpm_list_t* d = alpm_pkg_get_depends(pkg); module && d; d = d->next)
        if (const std::string dep = static_cast<alpm_depend_t*>(d->data)->name; a.kernels.contains(dep)) return dep;
    return "";
}

Package to_package(alpm_handle_t* handle, alpm_pkg_t* pkg, const Analysis& a, bool installed) {
    const char* arch = alpm_pkg_get_arch(pkg);
    Package p{alpm_pkg_get_name(pkg), alpm_pkg_get_version(pkg), arch ? arch : ""};
    if (const auto k = a.kernels.find(p.name); k != a.kernels.end()) {
        p.kernel_flavor = p.name;
        p.kernel_release = installed ? k->second : a.release(p.name, p.evr);
    }
    if (p.name.ends_with("-headers"))
        if (const std::string kernel = p.name.substr(0, p.name.size() - 8); a.kernels.contains(kernel))
            p.headers_release = a.release(kernel, p.evr);
    const bool known = alpm_db_get_pkg(alpm_get_localdb(handle), p.name.c_str());
    if (p.module_flavor = kernel_of_module(pkg, a, known); !p.module_flavor.empty()) {
        p.release_from_dates = !installed;
        p.module_release = installed ? a.module_releases.at(p.name) : release_by_build_date(handle, pkg, p.module_flavor, a);
    }
    if (!p.module_flavor.empty())
        p.nvidia_driver = required_driver(pkg);
    else if (is_nvidia_userspace(p.name))
        p.nvidia_driver = version_only(p.evr);
    return p;
}

// Corrupt metadata must not overflow the sums.
int64_t size_of(off_t bytes) { return std::clamp<int64_t>(bytes, 0, int64_t(1) << 40); }

void answer(void*, alpm_question_t* question) {
    // pacman's own defaults: replace packages, take the first provider, refuse the rest.
    question->any.answer = question->type == ALPM_QUESTION_REPLACE_PKG;
}

void describe_problems(alpm_handle_t* handle, alpm_list_t* data, Update& u) {
    const alpm_errno_t error = alpm_errno(handle);
    for (alpm_list_t* i = data; i; i = i->next) {
        if (error == ALPM_ERR_UNSATISFIED_DEPS) {
            const auto* miss = static_cast<alpm_depmissing_t*>(i->data);
            std::unique_ptr<char, void (*)(void*)> dep(alpm_dep_compute_string(miss->depend), std::free);
            u.problems.push_back(std::string(miss->target) + " needs " + dep.get() +
                                 (miss->causingpkg ? std::string(", broken by updating ") + miss->causingpkg : ""));
            alpm_depmissing_free(static_cast<alpm_depmissing_t*>(i->data));
        } else if (error == ALPM_ERR_CONFLICTING_DEPS) {
            const auto* c = static_cast<alpm_conflict_t*>(i->data);
            u.problems.push_back(std::string(alpm_pkg_get_name(c->package1)) + " conflicts with " +
                                 alpm_pkg_get_name(c->package2));
            alpm_conflict_free(static_cast<alpm_conflict_t*>(i->data));
        } else {
            std::free(i->data);  // names of packages for another architecture
        }
    }
    alpm_list_free(data);
    if (u.problems.empty()) u.problems.emplace_back(alpm_strerror(error));
}

}  // namespace

const Platform& platform() {
    static const Platform p{
        .update_command = "pacman -Syu",
        .refresh = "checkupdates (from pacman-contrib), then run willitboot again. Do not run pacman -Sy alone",
        .reload = "",
        .hold = "",  // Arch does not support partial updates
        .install = "sudo pacman -S --needed ",
        .free_space = "sudo pacman -Sc",
        .problem_advice = "what comes after it was not checked, even if pacman offers to go on. See https://archlinux.org/news",
        .snapshot_packages = {"snap-pac", "timeshift-autosnap"},
        .keeps_old_kernel = false,
        .remove_old_kernels = "free some space there, for example an unused fallback initramfs",
        .dkms_builds_at_boot = false,
    };
    return p;
}

int compare_versions(const std::string& a, const std::string& b) { return alpm_pkg_vercmp(a.c_str(), b.c_str()); }

Update simulate_update(const fs::path& root) {
    Config config;
    std::string section;
    read_config(root, root / "etc/pacman.conf", config, section);
    const fs::path dbpath = choose_dbpath(root, config.dbpath);

    // libalpm would create a missing database, and willitboot never writes.
    if (!fs::exists(dbpath / "local/ALPM_DB_VERSION"))
        throw std::runtime_error("no installed packages in " + (dbpath / "local").string());

    alpm_errno_t error{};
    std::unique_ptr<alpm_handle_t, int (*)(alpm_handle_t*)> handle(
        alpm_initialize(root.c_str(), dbpath.c_str(), &error), alpm_release);
    if (!handle) throw std::runtime_error("cannot open " + dbpath.string() + ": " + alpm_strerror(error));
    alpm_handle_t* h = handle.get();
    alpm_option_set_questioncb(h, answer, nullptr);
    for (const auto& name : config.ignored_packages) alpm_option_add_ignorepkg(h, name.c_str());
    for (const auto& name : config.ignored_groups) alpm_option_add_ignoregroup(h, name.c_str());
    utsname host{};
    uname(&host);
    for (const auto& arch : config.architectures)
        alpm_option_add_architecture(h, arch == "auto" ? host.machine : arch.c_str());

    Update u;
    int loaded = 0;
    for (const auto& repo : config.repos) {
        // Signatures are pacman's job when it installs. Here the databases are only read.
        // An interrupted download may leave a file of no size, which libalpm takes for an empty one.
        std::error_code ec;
        const auto size = fs::file_size(dbpath / "sync" / (repo + ".db"), ec);
        alpm_db_t* db = !ec && size > 0 ? alpm_register_syncdb(h, repo.c_str(), 0) : nullptr;
        if (const auto usage = config.usage.find(repo); db && usage != config.usage.end())
            alpm_db_set_usage(db, usage->second);
        if (db && (alpm_db_get_pkgcache(db) || alpm_errno(h) == ALPM_ERR_OK))  // it may be empty
            loaded++;
        else
            u.repos_without_cache.push_back(repo);
    }
    if (!loaded) throw std::runtime_error("no package databases in " + dbpath.string() + " (try: checkupdates)");
    if (const auto t = newest_database(dbpath)) u.metadata_age_days = std::difftime(std::time(nullptr), *t) / 86400;

    const Analysis analysis = analyse_installed(h);
    std::map<std::string, Package> after;
    for (alpm_list_t* i = alpm_db_get_pkgcache(alpm_get_localdb(h)); i; i = i->next) {
        u.before.push_back(to_package(h, static_cast<alpm_pkg_t*>(i->data), analysis, true));
        after[u.before.back().name] = u.before.back();
    }

    if (u.before.empty()) throw std::runtime_error("no installed packages in " + (dbpath / "local").string());

    // Nothing is ever committed, so no lock is needed and nothing can change.
    if (alpm_trans_init(h, ALPM_TRANS_FLAG_NOLOCK) != 0)
        throw std::runtime_error(std::string("cannot start a simulation: ") + alpm_strerror(alpm_errno(h)));
    alpm_list_t* problems = nullptr;
    if (alpm_sync_sysupgrade(h, 0) != 0 || alpm_trans_prepare(h, &problems) != 0) {
        describe_problems(h, problems, u);
        u.simulated = false;
    } else {
        std::map<std::string, alpm_pkg_t*> incoming;
        for (alpm_list_t* i = alpm_trans_get_add(h); i; i = i->next)
            incoming[alpm_pkg_get_name(static_cast<alpm_pkg_t*>(i->data))] = static_cast<alpm_pkg_t*>(i->data);
        for (alpm_list_t* i = alpm_trans_get_remove(h); i; i = i->next) {
            auto* pkg = static_cast<alpm_pkg_t*>(i->data);
            const std::string name = alpm_pkg_get_name(pkg);
            u.installed_growth_bytes -= size_of(alpm_pkg_get_isize(pkg));
            u.changes.push_back({Change::Erase, name, alpm_pkg_get_version(pkg), ""});
            after.erase(name);
        }
        for (const auto& [name, pkg] : incoming) {
            const std::string version = alpm_pkg_get_version(pkg);
            const auto old = after.find(name);
            const int order = old == after.end() ? 0 : alpm_pkg_vercmp(version.c_str(), old->second.evr.c_str());
            u.changes.push_back({old == after.end() ? Change::Install
                                 : order > 0        ? Change::Upgrade
                                 : order < 0        ? Change::Downgrade
                                                    : Change::Replace,
                                 name, old == after.end() ? "" : old->second.evr, version});
            if (alpm_pkg_t* current = alpm_db_get_pkg(alpm_get_localdb(h), name.c_str()))
                u.installed_growth_bytes -= size_of(alpm_pkg_get_isize(current));
            u.installed_growth_bytes += size_of(alpm_pkg_get_isize(pkg));
            u.download_bytes += size_of(alpm_pkg_get_size(pkg));
            after[name] = to_package(h, pkg, analysis, false);
        }
    }
    for (auto& [name, package] : after) u.after.push_back(std::move(package));
    alpm_trans_release(h);
    return u;
}
