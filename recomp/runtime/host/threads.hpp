// The runtime's host threads as the system sees them: their names (in a
// debugger, a profiler, a crash dump) and how it should run them.
#pragma once

namespace qilin::host {

void name_thread(const char* name);  // (kept, not copied: a constant)
// The calling thread's work can wait: after everything else, and on a hybrid
// processor on its efficiency cores.
void background_thread();
// The calling thread's work can wait too, but holds what others may want
// meanwhile (a graphics driver's locks): a little behind them, never so far
// that it stands still with one.
void helper_thread();
// The calling thread runs the game: macOS and iPadOS keep it on the
// performance cores (elsewhere they are what a busy thread gets).
void game_thread();
// Windows 11 stops honouring the millisecond timer (SDL asks for it) in a
// process whose windows are all covered or minimised: the guest's waits of
// a few milliseconds then took up to 15.6. Asked not to.
void keep_timer_resolution();

}  // namespace qilin::host
