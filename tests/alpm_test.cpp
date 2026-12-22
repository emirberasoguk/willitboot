// Arch backend, on small pacman databases. tests/arch-update.sh compares with pacman itself; this
// covers the situations that a healthy system does not show. Names carry the requirement ids.
#include <map>

#include "testing.h"

struct Pkg {
    std::string name, version;
    int built = 1000;
    std::vector<std::string> depends = {}, replaces = {}, conflicts = {}, files = {};
};

static std::string desc(const Pkg& p, bool installed) {
    std::string out;
    const auto field = [&](const char* key, const std::vector<std::string>& values) {
        if (values.empty()) return;
        out += std::string("%") + key + "%\n";
        for (const auto& v : values) out += v + "\n";
        out += "\n";
    };
    if (!installed) field("FILENAME", {p.name + "-" + p.version + "-any.pkg.tar.zst"});
    field("NAME", {p.name});
    field("VERSION", {p.version});
    field("ARCH", {"any"});
    field("BUILDDATE", {std::to_string(p.built)});
    field(installed ? "SIZE" : "ISIZE", {"1000"});
    field("DEPENDS", p.depends);
    field("REPLACES", p.replaces);
    field("CONFLICTS", p.conflicts);
    return out;
}

struct Machine : TempDir {
    std::string db = "var/lib/pacman/";
    void config(const std::string& text) const { write("etc/pacman.conf", "[options]\nArchitecture = auto\n" + text); }
    void installed(const std::vector<Pkg>& packages) const {
        write(db + "local/ALPM_DB_VERSION", "9\n");
        for (const auto& p : packages) {
            const std::string dir = db + "local/" + p.name + "-" + p.version;
            std::string files = p.files.empty() ? "" : "%FILES%\n";
            for (const auto& f : p.files) files += f + "\n";
            write(dir + "/desc", desc(p, true));
            write(dir + "/files", files);
        }
    }
    void repo(const std::string& name, const std::vector<Pkg>& packages) const {
        TempDir content;
        fs::create_directories(path / db / "sync");
        for (const auto& p : packages) content.write(p.name + "-" + p.version + "/desc", desc(p, false));
        const std::string command = "cd '" + content.path.string() + "' && find . -mindepth 1 -maxdepth 1 -printf '%P\\n' | tar -czf '" +
                                    (path / db / "sync" / (name + ".db")).string() + "' -T -";
        CHECK(std::system(command.c_str()) == 0);
    }
};

static const std::string modules = "usr/lib/modules/";
static const Pkg kernel_old{"linux", "7.3.5.arch1-1", 1000, {}, {}, {}, {modules + "7.3.5-arch1-1/", modules + "7.3.5-arch1-1/vmlinuz"}};
static const Pkg kernel_new{"linux", "7.3.9.arch1-1", 2000};
static const Pkg driver_old{"nvidia-open", "580-1", 1100, {"linux", "nvidia-utils=580"}, {}, {}, {modules + "7.3.5-arch1-1/extramodules/nvidia.ko"}};
static const Pkg utils_old{"nvidia-utils", "580-1"}, utils_new{"nvidia-utils", "590-1"};

static Pkg driver_new(int built) { return {"nvidia-open", "590-1", built, {"linux", "nvidia-utils=590"}}; }

static std::vector<Finding> judge(const Machine& m) { return run_checks(simulate_update(m.path), {}, platform()); }

static void r4_module_and_kernel() {
    Machine m;
    m.config("[core]\n");
    m.installed({kernel_old, driver_old, utils_old});
    m.repo("core", {kernel_new, driver_new(2100), utils_new});
    CHECK(has(judge(m), Status::Ok, "nvidia-open matches kernel 7.3.9-arch1-1"));
    CHECK(willitboot(m.path) == 0 && willitboot(m.path, "--list") == 0);
    m.repo("core", {kernel_new, driver_new(1900), utils_new});
    CHECK(has(judge(m), Status::Fail, "No nvidia-open for kernel 7.3.9-arch1-1"));
    CHECK(willitboot(m.path) == 2);
}

static void r4_release_of_a_first_kernel() {
    Machine m;
    m.config("[core]\n");
    m.installed({kernel_old, driver_old, utils_old});
    m.repo("core", {{"linux", "7.4.arch1-1", 2000}, driver_new(2100), utils_new});
    CHECK(has(judge(m), Status::Ok, "matches kernel 7.4.0-arch1-1"));
}

static void r4_r7_replaced_driver() {
    Machine m;
    m.config("[core]\n");
    Pkg old = driver_old;
    old.name = "nvidia";
    m.installed({kernel_old, old, utils_old});
    Pkg next = driver_new(2100);
    next.replaces = next.conflicts = {"nvidia"};
    m.repo("core", {kernel_new, next, utils_new});
    CHECK(!any(judge(m), Status::Fail) && has(judge(m), Status::Ok, "nvidia-open matches"));
    next.built = 1900;
    m.repo("core", {kernel_new, next, utils_new});
    CHECK(has(judge(m), Status::Fail, "No nvidia-open"));
}

static void r3_solver_gives_up() {
    Machine m;
    m.config("[core]\n");
    m.installed({kernel_old, driver_old, utils_old, {"app", "1-1"}, {"oldlib", "1-1"}});
    m.repo("core", {kernel_new, {"app", "2-1", 1000, {"newlib"}}, {"newlib", "1-1", 1000, {}, {}, {"oldlib"}}});
    CHECK(has(judge(m), Status::Unknown, "newlib conflicts with oldlib") && !any(judge(m), Status::Ok));
    CHECK(willitboot(m.path) == 1 && willitboot(m.path, "--list") == 1);
}

static void r2_incomplete_databases() {
    Machine m;
    m.config("[core]\n[extra]\n");
    CHECK(willitboot(m.path) == 1);
    CHECK(!fs::exists(m.path / m.db));  // libalpm would have created it
    m.installed({kernel_old, driver_old, utils_old});
    m.repo("extra", {utils_old});
    CHECK(has(judge(m), Status::Unknown, "core"));
    m.write(m.db + "sync/core.db", "");
    CHECK(has(judge(m), Status::Unknown, "core"));
    m.write(m.db + "sync/core.db", "garbage");
    CHECK(willitboot(m.path) == 1);
    m.repo("core", {});  // a repository may be empty
    CHECK(!any(judge(m), Status::Unknown));
}

static void r1_configuration() {
    Machine m;
    m.installed({kernel_old, driver_old, utils_old});
    m.repo("core", {kernel_new});
    m.repo("testing", {{"nvidia-open", "580-2", 2100, {"linux", "nvidia-utils=580"}}});
    m.config("[core]\n[testing]\n");
    CHECK(!any(judge(m), Status::Fail));
    m.config("[core]\n[testing]\nUsage = Sync Search Install\n");  // pacman does not upgrade from it
    CHECK(any(judge(m), Status::Fail));

    m.db = "srv/pacdb/";
    m.installed({kernel_old});
    m.repo("core", {kernel_old});
    m.config("DBPath = /srv/pacdb\n[core]\n");
    CHECK(simulate_update(m.path).changes.empty());
}

int main() {
    r1_configuration();
    r2_incomplete_databases();
    r3_solver_gives_up();
    r4_module_and_kernel();
    r4_release_of_a_first_kernel();
    r4_r7_replaced_driver();
    return finish();
}
