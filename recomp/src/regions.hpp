// A named part of .text: whether it is lifted, and the name reports use.
// The supported build's regions are in build.hpp.
#pragma once

#include <cstdint>
#include <string>

namespace qilin {

struct TextRegion {
    std::string name;
    uint32_t lo, hi;
    bool lifted;  // lifted as a whole region (the CRT and XAPI are lifted function by function)
};

}  // namespace qilin
