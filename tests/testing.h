// Shared by the test programs.
#pragma once

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

#include "checks.h"

namespace fs = std::filesystem;

inline int failures = 0;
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

inline bool has(const std::vector<Finding>& findings, Status status, const std::string& text) {
    for (const auto& f : findings)
        if (f.status == status && (f.title + "\n" + f.detail + "\n" + f.fix).find(text) != std::string::npos) return true;
    return false;
}

inline bool any(const std::vector<Finding>& findings, Status status) {
    for (const auto& f : findings)
        if (f.status == status) return true;
    return false;
}

inline int finish() {
    std::cout << (failures ? "FAILED\n" : "all passed\n");
    return failures != 0;
}
