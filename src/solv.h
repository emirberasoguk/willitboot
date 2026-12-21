// libsolv's Solvable has a member called `requires`, which is a keyword since C++20.
// Include libsolv through this header only, after the standard headers.
#pragma once

#define requires requires_
extern "C" {
#include <solv/evr.h>
#include <solv/pool.h>
#include <solv/poolarch.h>
#include <solv/poolvendor.h>
#include <solv/repo.h>
#include <solv/repo_solv.h>
#include <solv/solver.h>
#include <solv/transaction.h>
}
#undef requires
