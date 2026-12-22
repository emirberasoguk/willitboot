#pragma once

#include <filesystem>

#include "model.h"

struct s_Pool;  // libsolv

// The solver step alone, on a pool whose repositories are already loaded.
Update solve(s_Pool* pool, const std::filesystem::path& root);
