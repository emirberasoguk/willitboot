#include <unistd.h>

#include <cstdlib>
#include <exception>
#include <iostream>
#include <sstream>

#include "checks.h"
#include "system.h"

namespace {

constexpr int kOk = 0, kError = 1, kBlocked = 2;

constexpr const char* kHelp =
    "usage: willitboot [--list] [--root DIR] [--version] [--help]\n\n"
    "Says what a system update (zypper dup, pacman -Syu) would do to the next boot. Changes nothing, needs no root.\n\n"
    "  --list      print the simulated package changes and exit\n"
    "  --root DIR  check the system installed in DIR\n\n"
    "exit status: 0 nothing blocks, 1 could not check, 2 do not update yet\n";

void print_list(const Update& u) {
    static const char* const verbs[] = {"install", "upgrade", "downgrade", "replace", "remove"};
    for (const auto& c : u.changes)
        std::cout << verbs[c.kind] << ' ' << c.name << ' ' << (c.from.empty() ? "-" : c.from) << ' '
                  << (c.to.empty() ? "-" : c.to) << '\n';
}

int print_report(const Update& u, const System& s) {
    const bool color = isatty(STDOUT_FILENO) && !std::getenv("NO_COLOR");
    const auto paint = [&](const char* code) { return color ? code : ""; };
    const char *reset = paint("\033[0m"), *dim = paint("\033[2m"), *bold = paint("\033[1m");
    static const char* const marks[] = {"✓", "!", "✗"};
    static const char* const colors[] = {"\033[32m", "\033[33m", "\033[31m"};

    std::cout << "willitboot  (" << u.changes.size() << " package changes, running " << s.running_kernel << ")\n";
    bool blocked = false;
    for (const auto& f : run_checks(u, s, platform())) {
        const int level = int(f.status);
        blocked |= f.status == Status::Fail;
        std::cout << "  " << paint(colors[level]) << marks[level] << reset << ' ' << f.title << '\n';
        std::istringstream lines(f.detail);
        for (std::string line; std::getline(lines, line);)
            std::cout << "      " << dim << line << reset << '\n';
        if (!f.fix.empty()) std::cout << "      " << bold << "fix:" << reset << ' ' << f.fix << '\n';
    }
    std::cout << '\n' << (blocked ? "blocked - do not update until the ✗ items are fixed" : "nothing blocks the update") << '\n';
    return blocked ? kBlocked : kOk;
}

}  // namespace

int main(int argc, char** argv) {
    bool list = false;
    std::filesystem::path root = "/";
    for (int i = 1; i < argc; i++) {
        const std::string arg = argv[i];
        if (arg == "--list") {
            list = true;
        } else if (arg == "--root" && i + 1 < argc) {
            root = argv[++i];
        } else if (arg == "--version") {
            std::cout << "willitboot " VERSION "\n";
            return kOk;
        } else if (arg == "--help" || arg == "-h") {
            std::cout << kHelp;
            return kOk;
        } else {
            std::cerr << "willitboot: unknown argument " << arg << "\n\n" << kHelp;
            return kError;
        }
    }
    try {
        const Update update = simulate_update(root);
        if (!list) return print_report(update, read_system(root));
        print_list(update);
        return kOk;
    } catch (const std::exception& e) {
        std::cerr << "willitboot: " << e.what() << '\n';
        return kError;
    }
}
