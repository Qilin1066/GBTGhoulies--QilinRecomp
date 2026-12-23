// QILIN_PROFILE: a sampling profiler of the game thread, for stutter.
//
// QILIN_PROFILE=1 (or =<file>) records every frame's time and, about a
// thousand times a second, the game thread's call stack, each sample with
// the frame it fell in. At exit it writes a report (profile.txt in the
// working folder, or the file named): the run's average, 1% and 0.1% lows
// as the overlay counts them (ui/frame_times.hpp), the slowest frames, and
// where the slowest 1% of frames spent their time compared with the rest,
// by function, leaf and inclusive. Lifted guest functions are ordinary C++
// calls, so the host stack is the guest call stack as well. The stacks are
// Windows only (they need the build's PDB for names: see docs/frame-timing.md);
// elsewhere the report has the frames' times. <file>.frames.csv has every
// frame's.
#pragma once

#include <cstdint>

namespace qilin::host::profiler {

// The game thread, once per frame shown: the whole frame's time and the
// part before presenting (the game's own work). Frames marked `aside` (an
// F9 capture's) are counted apart, out of the lows and the comparison.
void frame(double total_ms, double game_ms, bool aside);
// The frame's wait (frame_pacing): how late the scheduler gave the game
// thread back (against the time it asked for) and how late the wait ended
// in all. Reported with the frame shown next.
void wait_ended(double sched_late_ms, double late_ms);

}  // namespace qilin::host::profiler
