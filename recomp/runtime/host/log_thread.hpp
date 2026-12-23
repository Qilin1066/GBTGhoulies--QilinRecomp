// What the program writes to stdout and stderr, taken to where it goes by a
// thread of its own (log_thread.cpp).
#pragma once

namespace qilin::host {

// From here on stdout and stderr are pipes, and a thread carries what comes
// out of them to the files, the console or the pipe they were: a line costs
// the thread that says it (the game's, the drawing's, the sound's) a copy in
// memory, however slow the disk, the antivirus or the program reading the
// log is. False, with nothing changed: QILIN_LOG_THREAD=0, or the system
// gave no pipe. The program's normal end finishes it (atexit); whatever ends
// the program another way calls qilin::finish_log (fatal.hpp) first.
//
// QILIN_SLOW_LOG=MS (a developer's): each write to the log's place waits that
// long first, as on a disk that is busy.
bool start_log_thread();

}  // namespace qilin::host
