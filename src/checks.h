#pragma once

#include "backend.h"

enum class Status { Ok, Warn, Fail };

struct Finding {
    Status status;
    std::string title;
    std::string detail = {};
    std::string fix = {};
};

// Newest kernel of every flavor in the list.
std::vector<const Package*> newest_kernels(const std::vector<Package>& packages);

std::vector<Finding> run_checks(const Update& update, const System& system, const Platform& platform);
