// The rules on hand-made facts: no package manager involved, so this runs on every system.
#include <unistd.h>

#include "system.h"
#include "testing.h"

static Package kernel(const std::string& version) {
    Package p{"linux", version, "x86_64"};
    p.kernel_flavor = "linux";
    p.kernel_release = version;
    return p;
}

static Package module(const std::string& release, const std::string& driver = "580") {
    Package p{"nvidia-open", driver + "-1", "x86_64"};
    p.module_flavor = "linux";
    p.module_release = release;
    p.nvidia_driver = driver;
    return p;
}

static Platform distro(bool keeps_old_kernel = true) {
    Platform p;
    p.update_command = "update";
    p.hold = "hold %";
    p.install = "install ";
    p.snapshot_packages = {"autosnap"};
    p.keeps_old_kernel = keeps_old_kernel;
    p.dkms_builds_at_boot = true;
    return p;
}

static System healthy() {
    System s;
    s.root_fstype = "btrfs";
    s.snapper_root_config = true;
    s.loader = "systemd-boot";
    s.root_space = Space{"/", 50ull << 30, 0};
    s.dkms_service_enabled = true;
    return s;
}

// From kernel 1-1 to 2-1, with whatever else is installed.
static Update kernel_update(std::vector<Package> others = {}) {
    Update u;
    u.before = {kernel("1-1"), {"dracut", "1", "x86_64"}, {"autosnap", "1", "x86_64"}};
    u.after = {kernel("2-1"), {"dracut", "1", "x86_64"}, {"autosnap", "1", "x86_64"}};
    for (const auto& p : others) u.after.push_back(p);
    u.changes = {{Change::Upgrade, "linux", "1-1", "2-1"}};
    u.metadata_age_days = 0.1;
    return u;
}

static std::vector<Finding> judge(const Update& u, const System& s = healthy(), const Platform& p = distro()) {
    return run_checks(u, s, p);
}

static void clean_update_has_no_complaints() {
    const auto f = judge(kernel_update({module("2-1")}));
    CHECK(!any(f, Status::Fail) && !any(f, Status::Warn));
}

static void r2_r8_r9_r11_unknown_is_not_ok() {
    Update u = kernel_update();
    u.metadata_age_days.reset();
    const auto f = judge(u, System{});
    CHECK(has(f, Status::Warn, "how old"));
    CHECK(has(f, Status::Warn, "/ is unknown"));
    CHECK(has(f, Status::Warn, "Cannot read free space"));
    CHECK(has(f, Status::Warn, "Boot loader unknown"));
    u.metadata_age_days = 9;
    CHECK(has(judge(u), Status::Warn, "9 days old"));
}

static void r4_module_for_another_kernel() {
    CHECK(has(judge(kernel_update({module("1-1")})), Status::Fail, "built for 1-1"));
    CHECK(has(judge(kernel_update({module("1-1")})), Status::Fail, "hold linux"));
    CHECK(has(judge(kernel_update({module("")})), Status::Fail, "built for another kernel"));
    Platform no_hold = distro();
    no_hold.hold.clear();
    CHECK(has(judge(kernel_update({module("1-1")}), healthy(), no_hold), Status::Fail, "do not update yet"));
}

static void r2_r3_missing_facts_are_not_a_yes() {
    Update u = kernel_update({module("2-1")});
    u.repos_without_cache = {"core"};
    CHECK(has(judge(u), Status::Unknown, "core"));
    u = kernel_update({module("2-1")});
    u.unsupported_locks = {"vim"};
    CHECK(has(judge(u), Status::Unknown, "vim"));
    u = kernel_update({module("2-1")});
    u.unreadable = {"/etc/x"};
    CHECK(has(judge(u), Status::Unknown, "/etc/x"));
    u = kernel_update({module("2-1")});
    u.installed_cache_outdated = true;
    CHECK(has(judge(u), Status::Warn, "changed after"));
    // The solver gave up: nothing may be said about the kernel, least of all that it is fine.
    u = kernel_update({module("2-1")});
    u.problems = {"a conflicts with b"};
    u.simulated = false;
    CHECK(has(judge(u), Status::Unknown, "a conflicts with b") && !any(judge(u), Status::Ok));
    u = Update{};
    CHECK(has(judge(u), Status::Unknown, "No packaged kernel"));
}

static void r5_each_kernel_loads_its_own_module() {
    Package lts = kernel("6-1"), old = module("6-1", "580"), userspace{"nvidia-utils", "590-1", "x86_64"};
    lts.name = lts.kernel_flavor = old.module_flavor = "linux-lts";
    old.name = "nvidia-open-lts";
    userspace.nvidia_driver = "590";
    CHECK(has(judge(kernel_update({lts, old, module("2-1", "590"), userspace})), Status::Fail, "module (580)"));
}

static void r6_dkms_only_blocks_a_new_kernel() {
    auto s = healthy();
    s.dkms = {{"nvidia", "590", {"1-1"}}};
    CHECK(has(judge(kernel_update(), s), Status::Fail, "for 2-1"));
    Update u = kernel_update();
    u.before = u.after;
    u.changes.clear();
    CHECK(has(judge(u, s), Status::Warn, "for 2-1") && !any(judge(u, s), Status::Fail));
    s.dkms = {{"a", "1", {"2-1"}}, {"b", "1", {}}};  // one of two built is not enough
    CHECK(has(judge(kernel_update(), s), Status::Warn, "DKMS cannot build a, b"));
    s.dkms.clear();
    s.dkms_without_source = {"gone"};
    CHECK(has(judge(kernel_update(), s), Status::Warn, "gone"));
}

static void r7_replaced_driver() {
    Update u = kernel_update();
    Package old = module("1-1");
    old.name = "nvidia";
    u.before.push_back(old);
    u.changes.push_back({Change::Erase, "nvidia", "580-1", ""});
    CHECK(has(judge(u), Status::Fail, "nvidia"));
    u.after.push_back(module("2-1"));  // nvidia-open takes its place
    CHECK(!any(judge(u), Status::Fail));
}

static void r5_driver_versions() {
    Package userspace{"nvidia-utils", "590-1", "x86_64"};
    userspace.nvidia_driver = "590";
    CHECK(has(judge(kernel_update({module("2-1", "580"), userspace})), Status::Fail, "nvidia-utils 590"));
    CHECK(!any(judge(kernel_update({module("2-1", "590"), userspace})), Status::Fail));
}

static void r7_removed_boot_package() {
    Update u = kernel_update();
    std::erase_if(u.after, [](const Package& p) { return p.name == "dracut" || p.name == "linux"; });
    u.changes = {{Change::Erase, "dracut", "1", ""}, {Change::Erase, "linux", "1-1", ""}};
    CHECK(has(judge(u), Status::Fail, "dracut, linux"));
    u = kernel_update();
    u.changes = {{Change::Erase, "grub2-x86_64-efi-bls", "1", ""}};
    CHECK(has(judge(u), Status::Fail, "grub2-x86_64-efi-bls"));
}

static void r8_rollback() {
    auto s = healthy();
    s.root_read_only = true;
    CHECK(has(judge(kernel_update(), s), Status::Fail, "read-only"));
    s = healthy();
    s.snapper_root_config = false;
    CHECK(has(judge(kernel_update(), s), Status::Warn, "snapper is not configured"));
    s = healthy();
    s.root_fstype = "ext4";
    CHECK(has(judge(kernel_update(), s), Status::Warn, "not btrfs"));
    Update u = kernel_update();
    std::erase_if(u.before, [](const Package& p) { return p.name == "autosnap"; });
    CHECK(has(judge(u), Status::Warn, "install autosnap"));
}

static void r9_r10_space() {
    auto s = healthy();
    s.boot_space = Space{"/boot", 100, 300};
    CHECK(has(judge(kernel_update(), s), Status::Warn, "/boot may run out"));
    s.boot_entry_bytes = 200;
    CHECK(has(judge(kernel_update(), s), Status::Fail, "Not enough space on /boot"));
    CHECK(has(judge(kernel_update(), s, distro(false)), Status::Warn, "/boot may run out"));
    s.boot_entry_bytes = 50;
    CHECK(has(judge(kernel_update(), s), Status::Ok, "Enough space on /boot"));
    Update big = kernel_update();
    big.download_bytes = 60ull << 30;
    CHECK(has(judge(big), Status::Fail, "Not enough space on /"));
    big = kernel_update();
    big.installed_growth_bytes = 60ll << 30;
    CHECK(has(judge(big), Status::Fail, "Not enough space on /"));
    s = healthy();
    s.unreadable_boot = "/boot";
    CHECK(has(judge(kernel_update(), s), Status::Warn, "Cannot read free space on /boot"));
}

static void r11_r12_boot_loader() {
    auto s = healthy();
    s.unmounted_boot = {"/boot"};
    CHECK(has(judge(kernel_update(), s), Status::Fail, "/boot is not mounted"));
    s = healthy();
    s.loader = "grub";
    CHECK(has(judge(kernel_update(), s), Status::Fail, "lose its tools"));
    Update u = kernel_update({{"grub", "2", "x86_64"}});
    CHECK(!any(judge(u, s), Status::Warn));
    s.loader = "grub2-bls";  // the BIOS package is not the loader that boots this machine
    const auto bios = judge(kernel_update({{"grub2-i386-pc", "2", "noarch"}, {"sdbootutil", "1", "noarch"}}), s);
    CHECK(has(bios, Status::Fail, "install grub2-x86_64-efi-bls"));
    s.loader = "grub";
    u.changes.push_back({Change::Upgrade, "grub", "1", "2"});
    CHECK(has(judge(u, s), Status::Warn, "grub-install"));
}

static void system_from_files() {
    TempDir root;
    root.write("proc/self/mounts", "/dev/a / btrfs ro,relatime 0 0\nsystemd-1 /efi autofs rw 0 0\n"
                                   "/dev/b /boot/efi vfat rw 0 0\n");
    root.write("etc/fstab", "# UUID=0 /boot ext4\nUUID=1 / btrfs\nUUID=2 /boot/ ext4\nUUID=3 /efi vfat\nUUID=4 /boot/efi vfat\n");
    root.write("etc/sysconfig/bootloader", "# comment\nLOADER_TYPE=\"systemd-boot\"\n");
    root.write("boot/efi/opensuse/7.3.9-1-default/linux-abc", std::string(10, 'x'));
    root.write("boot/efi/opensuse/7.3.9-1-default/initrd-def", std::string(20, 'x'));
    root.write("var/lib/dkms/razer/3.12/7.3.8-1-default/x86_64/log", "");
    root.write("var/lib/dkms/razer/3.12/source/dkms.conf", "");
    root.write("var/lib/dkms/gone/1/build/x", "");
    fs::create_symlink("/nonexistent", root.path / "var/lib/dkms/gone/1/source");
    root.write("boot/efi/lost+found/initrd-old", std::string(99, 'x'));
    auto s = read_system(root.path);
    CHECK(s.root_read_only);
    CHECK(s.loader == "systemd-boot");
    CHECK(s.boot_entry_bytes == 30u);
    CHECK(s.unmounted_boot == std::vector<std::string>{"/boot"});
    CHECK(s.dkms.size() == 1 && s.dkms[0].name == "razer" && s.dkms[0].built_for.contains("7.3.8-1-default"));

    CHECK(s.dkms_without_source == std::vector<std::string>{"gone"});
    if (geteuid() != 0) {  // a directory that cannot be read makes it an estimate
        root.write("boot/efi/secret/initrd", std::string(500, 'x'));
        root.write("boot/efi/later/linux-abc", "x");  // found before it, whatever the order of directories
        root.write("boot/efi/later/initrd-def", "x");
        fs::permissions(root.path / "boot/efi/secret", fs::perms::none);
        CHECK(!read_system(root.path).boot_entry_bytes);
        fs::permissions(root.path / "boot/efi/secret", fs::perms::owner_all);
    }
    fs::remove_all(root.path / "proc");  // --root on a system that is not running
    CHECK(read_system(root.path).unmounted_boot.empty());

    fs::remove(root.path / "etc/sysconfig/bootloader");
    std::string utf16("\6\0\0\0", 4);
    for (const char c : std::string("GRUB 2:2.14")) (utf16 += c) += '\0';
    root.write("sys/firmware/efi/efivars/LoaderInfo-4a67b082-0a4c-41cf-b6c7-440b29bb8c4f", utf16);
    CHECK(read_system(root.path).loader == "grub");
}

int main() {
    clean_update_has_no_complaints();
    r2_r8_r9_r11_unknown_is_not_ok();
    r4_module_for_another_kernel();
    r2_r3_missing_facts_are_not_a_yes();
    r5_driver_versions();
    r5_each_kernel_loads_its_own_module();
    r6_dkms_only_blocks_a_new_kernel();
    r7_replaced_driver();
    r7_removed_boot_package();
    r8_rollback();
    r9_r10_space();
    r11_r12_boot_loader();
    system_from_files();
    return finish();
}
