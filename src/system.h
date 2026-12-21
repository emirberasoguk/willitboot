#pragma once

#include <filesystem>

#include "model.h"

// Read-only look at the machine. Anything unreadable stays unset.
System read_system(const std::filesystem::path& root = "/");
