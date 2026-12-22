// openSUSE backend. Each test loads small repositories into the real solver, so what is tested is
// the outcome of an update, not a hand-written guess of it. Names carry the requirement ids.
#include <sys/stat.h>
#include <utime.h>

#include <cstdio>
#include <ctime>
#include <memory>

#include "solv.h"
#include "testing.h"
#include "zypp.h"
extern "C" {
#include <solv/repo_write.h>
#include <solv/testcase.h>
}

static std::string kernel(const std::string& version, const std::string& hash, const std::string& flavor = "default") {
    return "=Pkg: kernel-" + flavor + " " + version + " 1.1 x86_64\n=Prv: multiversion(kernel)\n=Prv: ksym(" + flavor +
           ":printk) = " + hash + "\n";
}

static std::string kmp(const std::string& driver, const std::string& kernel, const std::string& hash) {
    return "=Pkg: nvidia-open-driver-G06-signed-kmp-default " + driver + "_k" + kernel +
           "_1 1.1 x86_64\n=Prv: multiversion(kernel)\n=Req: ksym(default:printk) = " + hash + "\n";
}

static std::string package(const std::string& name, const std::string& version, const std::string& extra = "") {
    return "=Pkg: " + name + " " + version + " 1.1 x86_64\n" + extra;
}

static Update update(const std::string& installed, const std::string& available, const fs::path& root = "/nonexistent") {
    std::unique_ptr<Pool, void (*)(Pool*)> pool(pool_create(), pool_free);
    pool_setdisttype(pool.get(), DISTTYPE_RPM);
    pool_setarch(pool.get(), "x86_64");
    const auto load = [&](const char* name, std::string text) {
        text = "=Ver: 2.0\n" + text;  // 2.0 adds the self-provides that 3.0 wants spelled out
        FILE* fp = fmemopen(text.data(), text.size(), "r");
        Repo* repo = repo_create(pool.get(), name);
        testcase_add_testtags(repo, fp, 0);
        std::fclose(fp);
        return repo;
    };
    pool_set_installed(pool.get(), load("@System", installed));
    load("repo", available);
    Update u = solve(pool.get(), root);
    u.metadata_age_days = 0.1;
    return u;
}

static System healthy() {
    System s;
    s.root_fstype = "btrfs";
    s.snapper_root_config = true;
    s.loader = "grub2-bls";
    s.root_space = Space{"/", 50ull << 30, 0};
    s.dkms_service_enabled = true;
    return s;
}

static std::vector<Finding> judge(const Update& u, const System& s = healthy()) { return run_checks(u, s, platform()); }

static const std::string base = package("sdbootutil", "1") + package("grub2-x86_64-efi-bls", "2") +
                                package("snapper-zypp-plugin", "1") + package("dracut", "1");

static void r4_new_kernel_without_kmp() {
    const auto installed = base + kernel("7.3.8", "aaa") + kmp("580", "7.3.8", "aaa");
    const auto u = update(installed, installed + kernel("7.3.9", "bbb"));
    CHECK(u.problems.empty());  // the solver sees nothing wrong: this is why the tool exists
    CHECK(newest_kernels(u.after).at(0)->kernel_release == "7.3.9-1-default");
    const auto f = judge(u);
    CHECK(has(f, Status::Fail, "for kernel 7.3.9-1-default"));
    CHECK(has(f, Status::Fail, "addlock kernel-default"));
}

static void r4_kmp_arrives_with_kernel() {
    const auto installed = base + kernel("7.3.8", "aaa") + kmp("580", "7.3.8", "aaa");
    const auto f = judge(update(installed, base + kernel("7.3.9", "bbb") + kmp("580", "7.3.9", "bbb")));
    CHECK(!any(f, Status::Fail));
    CHECK(has(f, Status::Ok, "matches kernel 7.3.9-1-default"));
}

static void r4_old_kmp_with_unchanged_symbols() {
    const auto installed = base + kernel("7.3.8", "aaa") + kmp("580", "7.3.8", "aaa");
    const auto f = judge(update(installed, installed + kernel("7.3.9", "aaa")));
    CHECK(!any(f, Status::Fail));
}

static void r4_locked_kernel_is_safe() {
    TempDir root;
    root.write("etc/zypp/locks", "\ntype: package\nmatch_type: glob\ncase_sensitive: on\nsolvable_name: kernel-default\n");
    const auto installed = base + kernel("7.3.8", "aaa") + kmp("580", "7.3.8", "aaa");
    const auto u = update(installed, installed + kernel("7.3.9", "bbb"), root.path);
    CHECK(newest_kernels(u.after).at(0)->kernel_release == "7.3.8-1-default");
    CHECK(!any(judge(u), Status::Fail));
}

static void r5_userspace_ahead_of_module() {
    const auto module = kernel("7.3.8", "aaa") + kmp("580.1", "7.3.8", "aaa");
    const auto f = judge(update(base + module + package("nvidia-gl-G06", "580.1"),
                                     base + module + package("nvidia-gl-G06", "580.2")), healthy());
    CHECK(has(f, Status::Fail, "nvidia-gl-G06 580.2"));
}

static void r6_dkms() {
    const auto installed = base + kernel("7.3.8", "aaa");
    const auto without = update(installed, installed + kernel("7.3.9", "bbb"));
    auto s = healthy();
    s.dkms = {{"openrazer-driver", "3.12", {"7.3.8-1-default"}}};
    CHECK(has(judge(without, s), Status::Warn, "DKMS cannot build"));
    s.dkms[0].name = "nvidia";
    CHECK(has(judge(without, s), Status::Fail, "DKMS cannot build"));

    const auto devel = "=Pkg: kernel-default-devel 7.3.8 1.1 x86_64\n=Prv: multiversion(kernel)\n";
    const auto devel_new = "=Pkg: kernel-default-devel 7.3.9 1.1 x86_64\n=Prv: multiversion(kernel)\n";
    const auto with = update(installed + devel, installed + devel + kernel("7.3.9", "bbb") + devel_new);
    CHECK(has(judge(with, s), Status::Ok, "DKMS can build"));
    s.dkms_service_enabled = false;
    CHECK(has(judge(with, s), Status::Warn, "dkms.service is disabled"));
}

static void r3_unsolvable() {
    const auto installed = package("app", "1", "=Req: lib\n") + package("lib", "1") + kernel("7.3.8", "aaa");
    const auto u = update(installed, package("app", "2", "=Req: missing\n") + package("lib", "2", "=Con: app < 2\n") +
                                         kernel("7.3.8", "aaa"));
    CHECK(!u.problems.empty());
    CHECK(has(judge(u), Status::Unknown, "dependency problem"));
}

static void r1_missing_cache_is_an_error() {
    TempDir root;
    bool threw = false;
    try {
        simulate_update(root.path);
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
}

// A root directory with zypp caches, for everything that solve() alone does not cover.
struct Machine : TempDir {
    void cache(const std::string& repo, std::string text, int days_old = 0) const {
        text = "=Ver: 2.0\n" + text;
        std::unique_ptr<Pool, void (*)(Pool*)> pool(pool_create(), pool_free);
        pool_setdisttype(pool.get(), DISTTYPE_RPM);
        FILE* in = fmemopen(text.data(), text.size(), "r");
        Repo* r = repo_create(pool.get(), repo.c_str());
        testcase_add_testtags(r, in, 0);
        std::fclose(in);
        write("var/cache/zypp/solv/" + repo + "/solv", "");
        FILE* out = std::fopen((path / "var/cache/zypp/solv" / repo / "solv").c_str(), "w");
        repo_write(r, out);
        std::fclose(out);
        const std::string xml = "var/cache/zypp/raw/" + repo + "/repodata/repomd.xml";
        write(xml, "");
        const time_t then = std::time(nullptr) - days_old * 86400;
        const utimbuf times{then, then};
        utime((path / xml).c_str(), &times);
    }
    void repo(const std::string& name, const std::string& settings) const {
        write("etc/zypp/repos.d/" + name + ".repo", "[" + name + "]\n" + settings);
    }
};

static const std::string old_system = base + kernel("7.3.8", "aaa") + kmp("580", "7.3.8", "aaa");
static const std::string new_kernel = old_system + kernel("7.3.9", "bbb");

static void r1_exit_status() {
    Machine m;
    CHECK(willitboot(m.path) == 1);  // no cache at all
    m.cache("@System", old_system);
    m.repo("oss", "enabled=1\n");
    m.cache("oss", old_system);
    CHECK(willitboot(m.path) == 0 && willitboot(m.path, "--list") == 0);
    m.cache("oss", new_kernel);
    CHECK(willitboot(m.path) == 2);
    m.cache("oss", old_system);
    m.repo("other", "enabled=1\n");  // never refreshed
    CHECK(willitboot(m.path) == 1 && willitboot(m.path, "--list") == 1);
    m.cache("@System", "");
    CHECK(willitboot(m.path) == 1);
}

static void r2_repositories() {
    Machine m;
    m.cache("@System", old_system);
    m.cache("oss", old_system, 30);
    m.cache("fresh", package("x", "1"));
    m.cache("off", new_kernel, 60);
    m.repo("oss", "enabled=1\n");
    m.repo("fresh", "enabled=1\n");
    m.repo("off", "enabled=0\n");
    auto u = simulate_update(m.path);
    CHECK(u.changes.empty());  // a disabled repository counts for nothing
    CHECK(int(*u.metadata_age_days) == 30 && u.oldest_repo == "oss");
    for (const char* yes : {"True", "on", "YES", "1"}) {
        m.repo("off", std::string("enabled=") + yes + "\n");
        CHECK(!simulate_update(m.path).changes.empty());
    }
    m.repo("off", "enabled=0\n");
    fs::create_symlink("/nonexistent", m.path / "etc/zypp/repos.d/broken.repo");
    CHECK(simulate_update(m.path).unreadable.size() == 1);

    CHECK(!simulate_update(m.path).installed_cache_outdated);
    m.write("usr/lib/sysimage/rpm/Packages.db", "");
    const utimbuf later{std::time(nullptr) + 600, std::time(nullptr) + 600};
    utime((m.path / "usr/lib/sysimage/rpm/Packages.db").c_str(), &later);
    CHECK(simulate_update(m.path).installed_cache_outdated);
}

static void r1_priority_and_vendor() {
    Machine m;
    m.cache("@System", package("app", "1", "=Vnd: SUSE\n"));
    m.cache("low", package("app", "3", "=Vnd: SUSE\n"));
    m.cache("high", package("app", "2", "=Vnd: SUSE\n"));
    m.repo("low", "enabled=1\npriority=99\n");
    m.repo("high", "enabled=1\npriority=50\n");
    auto u = simulate_update(m.path);
    CHECK(u.changes.size() == 1 && u.changes[0].to == "2-1.1");
    m.cache("high", package("app", "2", "=Vnd: Packman\n"));
    m.repo("low", "enabled=0\n");
    CHECK(!simulate_update(m.path).problems.empty());  // dup asks before it changes the vendor
}

static void r2_locks_that_are_ignored() {
    TempDir root;
    root.write("etc/zypp/locks", "type: package\nmatch_type: exact\nsolvable_name: vim\nversion: > 9\n");
    const auto u = update(old_system, old_system, root.path);
    CHECK(u.unsupported_locks == std::vector<std::string>{"vim"});
}

static void r4_module_compiled_at_install() {
    const std::string kmp = "=Pkg: nvidia-driver-G06-kmp-default 580_k7.3.8_1 1.1 x86_64\n=Req: ksym(default:printk) = aaa\n";
    const auto f = judge(update(base + kernel("7.3.8", "aaa") + kmp, base + kernel("7.3.8", "aaa") + kmp));
    CHECK(has(f, Status::Warn, "compiled during installation"));
}

static void r5_userspace_of_older_cards() {
    const auto module = kernel("7.3.8", "aaa") +
                        "=Pkg: nvidia-gfxG05-kmp-default 470_k7.3.8_1 1.1 x86_64\n=Req: ksym(default:printk) = aaa\n";
    const auto f = judge(update(base + module + package("nvidia-glG05", "470"), base + module + package("nvidia-glG05", "471")));
    CHECK(has(f, Status::Fail, "nvidia-glG05 471"));
}

int main() {
    r1_exit_status();
    r1_priority_and_vendor();
    r2_repositories();
    r2_locks_that_are_ignored();
    r4_module_compiled_at_install();
    r5_userspace_of_older_cards();
    r1_missing_cache_is_an_error();
    r3_unsolvable();
    r4_new_kernel_without_kmp();
    r4_kmp_arrives_with_kernel();
    r4_old_kmp_with_unchanged_symbols();
    r4_locked_kernel_is_safe();
    r5_userspace_ahead_of_module();
    r6_dkms();
    return finish();
}
