// What the settings menu shows of a mod (host/mods.hpp).
#pragma once

#include <cstddef>
#include <string>

namespace qilin {

struct ModShown {
    std::string name;       // its folder's
    bool there = true;      // false: turned on, but gone from the mods folder
    size_t files = 0;       // that stand in for one of the disc's
    size_t left_out = 0;    // damaged, found so in this run
    std::string first_out;  // the first of those
    bool archive = false;   // no folder: a .zip or the like, which has to be unpacked
};

}  // namespace qilin
