#include "update.h"

#include <fnmatch.h>
#include <sys/utsname.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>

#include "solv.h"

namespace fs = std::filesystem;

namespace {

struct Jobs {
    Queue q;
    Jobs() { queue_init(&q); }
    ~Jobs() { queue_free(&q); }
    Jobs(const Jobs&) = delete;
    Jobs& operator=(const Jobs&) = delete;
    void add(Id how, Id what) { queue_push2(&q, how, what); }
};

std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == s.npos ? "" : s.substr(a, b - a + 1);
}

std::vector<fs::path> files_in(const fs::path& dir, const std::string& extension) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec))
        if (entry.path().extension() == extension) out.push_back(entry.path());
    std::sort(out.begin(), out.end());
    return out;
}

struct RepoConfig {
    std::string alias;
    bool enabled = true;
    int priority = 99;
};

std::vector<RepoConfig> read_repos(const fs::path& root) {
    std::vector<RepoConfig> repos;
    for (const auto& file : files_in(root / "etc/zypp/repos.d", ".repo")) {
        std::ifstream in(file);
        for (std::string line; std::getline(in, line);) {
            line = trim(line);
            if (line.starts_with("[") && line.ends_with("]")) {
                repos.push_back({line.substr(1, line.size() - 2)});
                continue;
            }
            const auto eq = line.find('=');
            if (repos.empty() || line.starts_with("#") || eq == line.npos) continue;
            const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
            if (key == "enabled") repos.back().enabled = value == "1" || value == "yes" || value == "true";
            if (key == "priority") repos.back().priority = std::atoi(value.c_str());
        }
    }
    return repos;
}

bool load(Pool* pool, const fs::path& file, const std::string& name, int priority, bool installed) {
    std::unique_ptr<FILE, int (*)(FILE*)> fp(std::fopen(file.c_str(), "re"), std::fclose);
    if (!fp) return false;
    Repo* repo = repo_create(pool, name.c_str());
    repo->priority = -priority;
    if (repo_add_solv(repo, fp.get(), 0) != 0)
        throw std::runtime_error("cannot read " + file.string() + ": " + pool_errstr(pool));
    if (installed) pool_set_installed(pool, repo);
    return true;
}

// Vendors listed together in vendors.d may replace each other.
void set_vendor_classes(Pool* pool, const fs::path& root) {
    std::vector<std::string> names;
    for (const auto& file : files_in(root / "etc/zypp/vendors.d", ".conf")) {
        std::ifstream in(file);
        for (std::string line; std::getline(in, line);) {
            line = trim(line);
            const auto eq = line.find('=');
            if (eq == line.npos || trim(line.substr(0, eq)) != "vendors") continue;
            for (size_t at = eq + 1; at < line.size();) {
                const size_t comma = std::min(line.find(',', at), line.size());
                names.push_back(trim(line.substr(at, comma - at)));
                at = comma + 1;
            }
            names.emplace_back();  // ends the class
        }
    }
    if (names.empty()) return;
    std::vector<const char*> raw;
    for (const auto& n : names) raw.push_back(n.empty() ? nullptr : n.c_str());
    raw.push_back(nullptr);
    pool_setvendorclasses(pool, raw.data());
}

void add_locks(Pool* pool, const fs::path& root, Jobs& jobs, Update& u) {
    std::ifstream in(root / "etc/zypp/locks");
    std::map<std::string, std::string> stanza;
    const auto apply = [&] {
        if (stanza.empty()) return;
        const std::string name = stanza["solvable_name"], match = stanza["match_type"], type = stanza["type"];
        const bool simple = !name.empty() && (type.empty() || type == "package") &&
                            (match.empty() || match == "exact" || match == "glob") && !stanza.contains("version") &&
                            !stanza.contains("repo");
        if (!simple) {
            u.unsupported_locks.push_back(name.empty() ? "(unnamed)" : name);
        } else {
            std::set<Id> names;
            Id p;
            FOR_POOL_SOLVABLES(p) {
                const char* n = pool_id2str(pool, pool->solvables[p].name);
                if (match == "exact" ? name == n : fnmatch(name.c_str(), n, 0) == 0)
                    names.insert(pool->solvables[p].name);
            }
            for (Id n : names) jobs.add(SOLVER_LOCK | SOLVER_SOLVABLE_NAME, n);
        }
        stanza.clear();
    };
    for (std::string line; std::getline(in, line);) {
        line = trim(line);
        const auto colon = line.find(':');
        if (line.empty())
            apply();
        else if (!line.starts_with("#") && colon != line.npos)
            stanza[trim(line.substr(0, colon))] = trim(line.substr(colon + 1));
    }
    apply();
}

// zypp keeps patterns, products and patches in the same pool as "pattern:name" etc.
bool is_package(Pool* pool, Id p) {
    const Solvable* s = pool->solvables + p;
    return !std::strchr(pool_id2str(pool, s->name), ':') && s->arch != ARCH_SRC &&
           s->arch != ARCH_NOSRC;
}

std::set<std::string> ksyms(Pool* pool, Id p, Id key) {
    std::set<std::string> out;
    Queue q;
    queue_init(&q);
    solvable_lookup_deparray(pool->solvables + p, key, &q, 0);
    for (int i = 0; i < q.count; i++) {
        const std::string dep = pool_dep2str(pool, q.elements[i]);
        if (dep.starts_with("ksym(")) out.insert(dep);
    }
    queue_free(&q);
    return out;
}

Package to_package(Pool* pool, Id p) {
    const Solvable* s = pool->solvables + p;
    Package out{pool_id2str(pool, s->name), pool_id2str(pool, s->evr), pool_id2str(pool, s->arch), {}, {}};
    if (out.name.starts_with("kernel-") || out.name.find("-kmp-") != out.name.npos) {
        out.ksym_provides = ksyms(pool, p, SOLVABLE_PROVIDES);
        out.ksym_requires = ksyms(pool, p, SOLVABLE_REQUIRES);
    }
    return out;
}

void collect(Pool* pool, Solver* solver, Update& u) {
    Transaction* trans = solver_create_transaction(solver);
    const auto text = [&](Id p, Id Solvable::*field) { return std::string(pool_id2str(pool, pool->solvables[p].*field)); };

    Queue left;
    queue_init(&left);
    transaction_installedresult(trans, &left);
    for (int i = 0; i < left.count; i++)
        if (is_package(pool, left.elements[i])) u.after.push_back(to_package(pool, left.elements[i]));
    queue_free(&left);

    constexpr int mode = SOLVER_TRANSACTION_SHOW_ACTIVE | SOLVER_TRANSACTION_SHOW_OBSOLETES |
                         SOLVER_TRANSACTION_CHANGE_IS_REINSTALL;
    for (int i = 0; i < trans->steps.count; i++) {
        const Id p = trans->steps.elements[i];
        if (!is_package(pool, p)) continue;
        const Solvable* s = pool->solvables + p;
        const Id old = transaction_obs_pkg(trans, p);
        if (s->repo == pool->installed) {
            // Upgraded packages are reported once, from the new package's side.
            if (!old) u.changes.push_back({Change::Erase, text(p, &Solvable::name), text(p, &Solvable::evr), ""});
            continue;
        }
        u.download_bytes += solvable_lookup_num(const_cast<Solvable*>(s), SOLVABLE_DOWNLOADSIZE, 0);
        Change::Kind kind = Change::Install;
        switch (transaction_type(trans, p, mode)) {
            case SOLVER_TRANSACTION_UPGRADE: kind = Change::Upgrade; break;
            case SOLVER_TRANSACTION_DOWNGRADE: kind = Change::Downgrade; break;
            case SOLVER_TRANSACTION_REINSTALL:
            case SOLVER_TRANSACTION_CHANGE:
            case SOLVER_TRANSACTION_OBSOLETES: kind = Change::Replace; break;
        }
        u.changes.push_back({kind, text(p, &Solvable::name),
                             kind == Change::Install || !old ? "" : text(old, &Solvable::evr),
                             text(p, &Solvable::evr)});
    }
    u.installed_growth_bytes = int64_t(transaction_calc_installsizechange(trans)) * 1024;
    transaction_free(trans);
}

}  // namespace

Update solve(Pool* pool, const fs::path& root) {
    Update u;
    set_vendor_classes(pool, root);
    pool_addfileprovides(pool);
    pool_createwhatprovides(pool);

    Jobs jobs;
    jobs.add(SOLVER_DISTUPGRADE | SOLVER_SOLVABLE_ALL, 0);
    jobs.add(SOLVER_MULTIVERSION | SOLVER_SOLVABLE_PROVIDES, pool_str2id(pool, "multiversion(kernel)", 1));
    add_locks(pool, root, jobs, u);

    std::unique_ptr<Solver, void (*)(Solver*)> solver(solver_create(pool), solver_free);
    // The values `zypper dup` uses by default: sync versions with the repos, keep the vendor.
    solver_set_flag(solver.get(), SOLVER_FLAG_DUP_ALLOW_DOWNGRADE, 1);
    solver_set_flag(solver.get(), SOLVER_FLAG_DUP_ALLOW_NAMECHANGE, 1);
    solver_set_flag(solver.get(), SOLVER_FLAG_DUP_ALLOW_ARCHCHANGE, 1);
    solver_set_flag(solver.get(), SOLVER_FLAG_DUP_ALLOW_VENDORCHANGE, 0);
    solver_set_flag(solver.get(), SOLVER_FLAG_SPLITPROVIDES, 1);

    const int problems = solver_solve(solver.get(), &jobs.q);
    for (Id i = 1; i <= problems; i++) u.problems.push_back(solver_problem2str(solver.get(), i));

    Id p;
    Solvable* s;
    if (pool->installed) {
        FOR_REPO_SOLVABLES(pool->installed, p, s) {
            if (is_package(pool, p)) u.before.push_back(to_package(pool, p));
        }
    }
    collect(pool, solver.get(), u);
    return u;
}

Update simulate_update(const fs::path& root) {
    const fs::path cache = root / "var/cache/zypp/solv";
    std::unique_ptr<Pool, void (*)(Pool*)> pool(pool_create(), pool_free);
    pool_setdisttype(pool.get(), DISTTYPE_RPM);
    utsname host{};
    uname(&host);
    pool_setarch(pool.get(), host.machine);

    if (!load(pool.get(), cache / "@System/solv", "@System", 99, true))
        throw std::runtime_error("no zypp cache at " + (cache / "@System/solv").string() +
                                 " (is this openSUSE? try: sudo zypper refresh)");
    std::vector<std::string> without_cache;
    int loaded = 0;
    for (const auto& repo : read_repos(root)) {
        if (!repo.enabled) continue;
        std::string dir = repo.alias;
        std::replace(dir.begin(), dir.end(), '/', '_');
        if (load(pool.get(), cache / dir / "solv", repo.alias, repo.priority, false))
            loaded++;
        else
            without_cache.push_back(repo.alias);
    }
    if (!loaded) throw std::runtime_error("no cached repository metadata (try: sudo zypper refresh)");

    Update u = solve(pool.get(), root);
    u.repos_without_cache = std::move(without_cache);
    return u;
}
