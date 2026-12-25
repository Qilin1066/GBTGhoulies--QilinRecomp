// Windows ending the session (signing out, shutting down, restarting): the game
// ends as with its window's close button, its save and settings written.
#pragma once

#include <chrono>

namespace qilin::host {

// `ask` is called once the session does end, on a thread of its own; Windows,
// which ends the process soon after, is then held for `limit` (the system gives
// a program five seconds). Does nothing on other systems, or the second time.
void watch_session_end(void (*ask)(), std::chrono::milliseconds limit);

// The session or the console is ending: nobody is there to answer a question.
bool session_ending();
void session_ends();

// The hidden window that hears of it (an HWND), or null: for the test.
void* session_window();

}  // namespace qilin::host
