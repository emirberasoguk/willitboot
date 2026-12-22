// Each test loads small repositories into the real solver, so what is tested is the outcome
// of an update, not a hand-written guess of it. Names carry the requirement ids.
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>

#include "checks.h"
#include "solv.h"
#include "system.h"
#include "update.h"
extern "C" {
#include <solv/testcase.h>
}

namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::cerr << __func__ << ":" << __LINE__ << ": " #cond "\n";          \
            failures++;                                                           \
        }                                                                         \
    } while (0)

struct TempDir {
    fs::path path;
    TempDir() {
        std::string t = (fs::temp_directory_path() / "willitboot-XXXXXX").string();
        path = mkdtemp(t.data());
    }
    ~TempDir() { fs::remove_all(path); }
    void write(const std::string& file, const std::string& text) const {
        fs::create_directories((path / file).parent_path());
        std::ofstream(path / file) << text;
    }
};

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
    return solve(pool.get(), root);
}

static System healthy() {
    System s;
    s.root_fstype = "btrfs";
    s.snapper_root_config = true;
    s.loader_type = "grub2-bls";
    s.root_space = Space{"/", 50ull << 30, 0};
    s.metadata_age_days = 0.1;
    s.dkms_service_enabled = true;
    return s;
}

static const std::string base = package("sdbootutil", "1") + package("grub2-x86_64-efi-bls", "2") +
                                package("snapper-zypp-plugin", "1") + package("dracut", "1");

static bool has(const std::vector<Finding>& findings, Status status, const std::string& text) {
    for (const auto& f : findings)
        if (f.status == status && (f.title + "\n" + f.detail + "\n" + f.fix).find(text) != std::string::npos) return true;
    return false;
}

static bool any(const std::vector<Finding>& findings, Status status) {
    for (const auto& f : findings)
        if (f.status == status) return true;
    return false;
}

static void r4_new_kernel_without_kmp() {
    const auto installed = base + kernel("7.3.8", "aaa") + kmp("580", "7.3.8", "aaa");
    const auto u = update(installed, installed + kernel("7.3.9", "bbb"));
    CHECK(u.problems.empty());  // the solver sees nothing wrong: this is why the tool exists
    CHECK(newest_kernels(u.after).at(0).release == "7.3.9-1-default");
    const auto f = run_checks(u, healthy());
    CHECK(has(f, Status::Fail, "for kernel 7.3.9-1-default"));
    CHECK(has(f, Status::Fail, "addlock kernel-default"));
}

static void r4_kmp_arrives_with_kernel() {
    const auto installed = base + kernel("7.3.8", "aaa") + kmp("580", "7.3.8", "aaa");
    const auto f = run_checks(update(installed, base + kernel("7.3.9", "bbb") + kmp("580", "7.3.9", "bbb")), healthy());
    CHECK(!any(f, Status::Fail));
    CHECK(has(f, Status::Ok, "matches kernel 7.3.9-1-default"));
}

static void r4_old_kmp_with_unchanged_symbols() {
    const auto installed = base + kernel("7.3.8", "aaa") + kmp("580", "7.3.8", "aaa");
    const auto f = run_checks(update(installed, installed + kernel("7.3.9", "aaa")), healthy());
    CHECK(!any(f, Status::Fail));
}

static void r4_locked_kernel_is_safe() {
    TempDir root;
    root.write("etc/zypp/locks", "\ntype: package\nmatch_type: glob\ncase_sensitive: on\nsolvable_name: kernel-default\n");
    const auto installed = base + kernel("7.3.8", "aaa") + kmp("580", "7.3.8", "aaa");
    const auto u = update(installed, installed + kernel("7.3.9", "bbb"), root.path);
    CHECK(newest_kernels(u.after).at(0).release == "7.3.8-1-default");
    CHECK(!any(run_checks(u, healthy()), Status::Fail));
}

static void r5_userspace_ahead_of_module() {
    const auto module = kernel("7.3.8", "aaa") + kmp("580.1", "7.3.8", "aaa");
    const auto f = run_checks(update(base + module + package("nvidia-gl-G06", "580.1"),
                                     base + module + package("nvidia-gl-G06", "580.2")), healthy());
    CHECK(has(f, Status::Fail, "nvidia-gl-G06 580.2"));
}

static void r6_dkms() {
    const auto installed = base + kernel("7.3.8", "aaa");
    const auto without = update(installed, installed + kernel("7.3.9", "bbb"));
    auto s = healthy();
    s.dkms = {{"openrazer-driver", "3.12", {"7.3.8-1-default"}}};
    CHECK(has(run_checks(without, s), Status::Warn, "DKMS cannot build"));
    s.dkms[0].name = "nvidia";
    CHECK(has(run_checks(without, s), Status::Fail, "DKMS cannot build"));

    const auto devel = "=Pkg: kernel-default-devel 7.3.8 1.1 x86_64\n=Prv: multiversion(kernel)\n";
    const auto devel_new = "=Pkg: kernel-default-devel 7.3.9 1.1 x86_64\n=Prv: multiversion(kernel)\n";
    const auto with = update(installed + devel, installed + devel + kernel("7.3.9", "bbb") + devel_new);
    CHECK(has(run_checks(with, s), Status::Ok, "DKMS can build"));
    s.dkms_service_enabled = false;
    CHECK(has(run_checks(with, s), Status::Warn, "dkms.service is disabled"));
}

static void r7_removed_boot_package() {
    const auto installed = base + kernel("7.3.8", "aaa");
    Update u = update(installed, installed);
    std::erase_if(u.after, [](const Package& p) { return p.name == "dracut"; });
    u.changes.push_back({Change::Erase, "dracut", "1-1.1", ""});
    CHECK(has(run_checks(u, healthy()), Status::Fail, "dracut"));
}

static void r8_rollback() {
    const auto u = update(base + kernel("7.3.8", "aaa"), base + kernel("7.3.8", "aaa"));
    CHECK(!any(run_checks(u, healthy()), Status::Warn));
    auto s = healthy();
    s.root_read_only = true;
    CHECK(has(run_checks(u, s), Status::Fail, "read-only"));
    s = healthy();
    s.root_fstype = "ext4";
    CHECK(has(run_checks(u, s), Status::Warn, "not btrfs"));
}

static void r9_r10_space() {
    const auto installed = base + kernel("7.3.8", "aaa");
    const auto u = update(installed, installed + kernel("7.3.9", "bbb"));
    auto s = healthy();
    s.boot_space = Space{"/boot/efi", 100, 300};
    CHECK(has(run_checks(u, s), Status::Warn, "/boot/efi may run out"));
    s.boot_entry_bytes = 200;
    CHECK(has(run_checks(u, s), Status::Fail, "Not enough space on /boot/efi"));
    s.boot_entry_bytes = 50;
    CHECK(has(run_checks(u, s), Status::Ok, "Enough space on /boot/efi"));

    Update big = u;
    big.download_bytes = 60ull << 30;
    CHECK(has(run_checks(big, healthy()), Status::Fail, "Not enough space on /"));
}

static void r2_r3_r11_doubt_is_not_ok() {
    const auto installed = package("app", "1", "=Req: lib\n") + package("lib", "1") + kernel("7.3.8", "aaa");
    const auto u = update(installed, package("app", "2", "=Req: missing\n") + package("lib", "2", "=Con: app < 2\n") +
                                         kernel("7.3.8", "aaa"));
    CHECK(!u.problems.empty());
    System nothing_known;
    const auto f = run_checks(u, nothing_known);
    CHECK(has(f, Status::Warn, "dependency problem"));
    CHECK(has(f, Status::Warn, "how old"));
    CHECK(has(f, Status::Warn, "Bootloader unknown"));
    CHECK(has(f, Status::Warn, "Cannot read free space"));
}

static void system_from_files() {
    TempDir root;
    root.write("proc/self/mounts", "/dev/a / btrfs ro,relatime 0 0\nsystemd-1 /boot/efi autofs rw 0 0\n"
                                   "/dev/b /boot/efi vfat rw 0 0\n");
    root.write("etc/sysconfig/bootloader", "# comment\nLOADER_TYPE=\"systemd-boot\"\n");
    root.write("boot/efi/opensuse/7.3.9-1-default/linux-abc", std::string(10, 'x'));
    root.write("boot/efi/opensuse/7.3.9-1-default/initrd-def", std::string(20, 'x'));
    root.write("var/lib/dkms/razer/3.12/7.3.8-1-default/x86_64/log", "");
    root.write("var/lib/dkms/razer/3.12/source/dkms.conf", "");
    const auto s = read_system(root.path);
    CHECK(s.root_read_only);
    CHECK(s.loader_type == "systemd-boot");
    CHECK(s.boot_entry_bytes == 30u);
    CHECK(s.dkms.size() == 1 && s.dkms[0].name == "razer" && s.dkms[0].built_for.contains("7.3.8-1-default"));
    CHECK(!s.metadata_age_days);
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
    r2_r3_r11_doubt_is_not_ok();
    r4_new_kernel_without_kmp();
    r4_kmp_arrives_with_kernel();
    r4_old_kmp_with_unchanged_symbols();
    r4_locked_kernel_is_safe();
    r5_userspace_ahead_of_module();
    r6_dkms();
    r7_removed_boot_package();
    r8_rollback();
    r9_r10_space();
    system_from_files();
    std::cout << (failures ? "FAILED\n" : "all passed\n");
    return failures != 0;
}
