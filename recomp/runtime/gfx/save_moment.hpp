// When the shaders the graphics driver has compiled are written to the disk:
// not in the middle of play, where many megabytes copied and written at once
// can be felt, but while the settings menu is open, and at the end of the run.
#pragma once

#include <chrono>

namespace qilin::gfx {

// In play they wait this long at most, so that a run that ends badly loses
// little; less on a phone, which ends an app put aside without asking it.
#if defined(__ANDROID__) || defined(QILIN_IOS)
inline constexpr std::chrono::minutes kMostUnsaved{1};
#else
inline constexpr std::chrono::minutes kMostUnsaved{10};
#endif

// `resting`: the game waits (its menu is open). `last` and `first`: how long
// ago the newest and the oldest shader not yet written was made. (The newest
// is waited out: they come in groups.)
constexpr bool shaders_due(bool resting, std::chrono::nanoseconds last, std::chrono::nanoseconds first) {
    return resting ? last > std::chrono::seconds(1) : last > std::chrono::seconds(5) && first > kMostUnsaved;
}

}  // namespace qilin::gfx
