// The graphics driver loaded while the game starts (driver_ahead.cpp).
#pragma once

#include <thread>

namespace qilin::gfx {

// From its making to its end a thread has the Vulkan loader find and load the
// driver, which took over 100 ms of a start: the game's thread reads the
// executable and sets up its memory meanwhile. The renderer finds it there.
// (On Windows; elsewhere it does nothing.) Its end waits for the thread, so
// no way out of main leaves one inside the driver.
class DriverAhead {
public:
    DriverAhead();
    ~DriverAhead() { wait(); }
    DriverAhead(const DriverAhead&) = delete;
    DriverAhead& operator=(const DriverAhead&) = delete;
    static void wait();  // for the one there is, by the thread that made it
};

}  // namespace qilin::gfx
