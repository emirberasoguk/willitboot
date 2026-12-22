#pragma once

#include "backend.h"

// Unknown: something is missing that could hide a Fail, so "nothing blocks" would be a guess.
enum class Status { Ok, Warn, Unknown, Fail };

struct Finding {
    Status status;
    std::string title;
    std::string detail = {};
    std::string fix = {};
};

// Newest kernel of every flavor in the list.
std::vector<const Package*> newest_kernels(const std::vector<Package>& packages);

std::vector<Finding> run_checks(const Update& update, const System& system, const Platform& platform);
