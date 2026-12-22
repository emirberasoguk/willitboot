// The rules on hand-made facts: no package manager involved, so this runs on every system.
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
}

static void r8_rollback() {
    auto s = healthy();
    s.root_read_only = true;
    CHECK(has(judge(kernel_update(), s), Status::Fail, "read-only"));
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
    u.changes.push_back({Change::Upgrade, "grub", "1", "2"});
    CHECK(has(judge(u, s), Status::Warn, "grub-install"));
}

static void system_from_files() {
    TempDir root;
    root.write("proc/self/mounts", "/dev/a / btrfs ro,relatime 0 0\nsystemd-1 /efi autofs rw 0 0\n"
                                   "/dev/b /boot/efi vfat rw 0 0\n");
    root.write("etc/fstab", "# UUID=0 /boot ext4\nUUID=1 / btrfs\nUUID=2 /boot ext4\nUUID=3 /efi vfat\nUUID=4 /boot/efi vfat\n");
    root.write("etc/sysconfig/bootloader", "# comment\nLOADER_TYPE=\"systemd-boot\"\n");
    root.write("boot/efi/opensuse/7.3.9-1-default/linux-abc", std::string(10, 'x'));
    root.write("boot/efi/opensuse/7.3.9-1-default/initrd-def", std::string(20, 'x'));
    root.write("var/lib/dkms/razer/3.12/7.3.8-1-default/x86_64/log", "");
    root.write("var/lib/dkms/razer/3.12/source/dkms.conf", "");
    auto s = read_system(root.path);
    CHECK(s.root_read_only);
    CHECK(s.loader == "systemd-boot");
    CHECK(s.boot_entry_bytes == 30u);
    CHECK(s.unmounted_boot == std::vector<std::string>{"/boot"});
    CHECK(s.dkms.size() == 1 && s.dkms[0].name == "razer" && s.dkms[0].built_for.contains("7.3.8-1-default"));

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
    r5_driver_versions();
    r7_removed_boot_package();
    r8_rollback();
    r9_r10_space();
    r11_r12_boot_loader();
    system_from_files();
    return finish();
}
