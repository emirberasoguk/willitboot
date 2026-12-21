#pragma once

#include <filesystem>

#include "model.h"

struct s_Pool;  // libsolv

// Simulate `zypper dup` from zypp's cache under `root`. Throws std::runtime_error.
Update simulate_update(const std::filesystem::path& root = "/");

// The solver step alone, on a pool whose repositories are already loaded.
Update solve(s_Pool* pool, const std::filesystem::path& root);
