// One of these is compiled in: zypp.cpp or alpm.cpp.
#pragma once

#include <filesystem>

#include "model.h"

const Platform& platform();

int compare_versions(const std::string& a, const std::string& b);

// Simulate the update from the package manager's own cache under `root`.
// Throws std::runtime_error.
Update simulate_update(const std::filesystem::path& root = "/");
