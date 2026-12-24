// A lost graphics device (VK_ERROR_DEVICE_LOST: its driver updated or reset,
// a card pulled out), on its way from the Vulkan call that met it to whoever
// can go on without that renderer: the render thread's wrapper
// (threaded_renderer.cpp; docs/graphics.md, "A lost device"). Only a thread
// that says it catches one is thrown one; on any other it ends the run
// (renderer.cpp, fatal).
#pragma once

#include <chrono>
#include <string>
#include <utility>

namespace qilin::gfx {

// (Not a std::exception: what catches those means something smaller.)
struct DeviceLost {
    std::string text;  // what the run would have ended with
};

enum class Catches : unsigned char {
    None,
    Loss,       // a lost device
    AnyFailure  // whatever would end the run: a renderer being made, which can be tried again
};
inline thread_local Catches t_catches = Catches::None;

// A Vulkan call of the overlay's (ImGui's own, which goes on whatever the
// answer, into memory it wasn't given) was answered `result`, a VkResult that
// is no success: thrown like the renderer's own if the device is lost
// (renderer.cpp).
void overlay_failed(int result);

struct Catching {
    explicit Catching(Catches what) : was(std::exchange(t_catches, what)) {}
    ~Catching() { t_catches = was; }
    Catching(const Catching&) = delete;
    Catching& operator=(const Catching&) = delete;
    const Catches was;
};

// Whether the run goes on after a loss: twice in ten minutes. A card that
// hangs over the game's own work would be lost again as soon as it draws.
class LossWatch {
public:
    using Time = std::chrono::steady_clock::time_point;
    bool goes_on(Time now) {
        const auto lately = [&](const Time& t) { return t != Time{} && now - t < std::chrono::minutes(10); };
        if (lately(before_) && lately(last_)) return false;
        before_ = std::exchange(last_, now);
        return true;
    }

private:
    Time before_{}, last_{};
};

}  // namespace qilin::gfx
