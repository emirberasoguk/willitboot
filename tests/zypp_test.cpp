// openSUSE backend. Each test loads small repositories into the real solver, so what is tested is
// the outcome of an update, not a hand-written guess of it. Names carry the requirement ids.
#include <cstdio>
#include <memory>

#include "solv.h"
#include "testing.h"
#include "zypp.h"
extern "C" {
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
    CHECK(has(judge(u), Status::Warn, "dependency problem"));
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

int main() {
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
