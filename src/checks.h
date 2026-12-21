#pragma once

#include "model.h"

enum class Status { Ok, Warn, Fail };

struct Finding {
    Status status;
    std::string title;
    std::string detail = {};
    std::string fix = {};
};

struct Kernel {
    std::string flavor;   // default
    std::string release;  // 7.3.9-1-default, as in uname -r
    const Package* package;
};

// Newest kernel of every flavor in the list.
std::vector<Kernel> newest_kernels(const std::vector<Package>& packages);

std::vector<Finding> run_checks(const Update& update, const System& system);
