#include "driver_ahead.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <system_error>
#include <vector>

#include "vulkan_layers.hpp"
#include "volk.h"

namespace qilin::gfx {
namespace {

std::thread& worker() {
    static struct Worker {
        std::thread t;
        ~Worker() {  // (an exit before the renderer)
            if (t.joinable()) t.join();
        }
    } w;
    return w.t;
}

// An instance of its own, by functions of its own (volk's are the renderer's
// to set), asked which devices there are. It stays to the end of the run: with
// the last one gone the loader may let go of the driver again.
void load() {
    const HMODULE loader = LoadLibraryA("vulkan-1.dll");  // (as volk and SDL name it)
    if (!loader) return;                                  // (the renderer says so)
    const auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(loader, "vkGetInstanceProcAddr")));
    const auto create = get ? reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance")) : nullptr;
    if (!create) return;
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "qilin";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (create(&info, nullptr, &instance) != VK_SUCCESS) return;
    if (const auto devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(get(instance, "vkEnumeratePhysicalDevices"))) {
        uint32_t n = 0;
        devices(instance, &n, nullptr);
    }
}

// Windows takes the first window a process makes for its word on scaled
// screens. A driver or an overlay that makes one as it loads would speak
// before SDL does, and the game's window be enlarged, blurred: so what SDL
// asks for (Windows 10 1703 and later) is asked for before.
void scale_ourselves() {
    const HMODULE user = LoadLibraryA("user32.dll");
    using Set = BOOL(WINAPI*)(HANDLE);
    const auto set = user ? reinterpret_cast<Set>(reinterpret_cast<void*>(GetProcAddress(user, "SetProcessDpiAwarenessContext"))) : nullptr;
    if (set) set(reinterpret_cast<HANDLE>(intptr_t(-4)));  // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
}

}  // namespace

DriverAhead::DriverAhead() {
    // (The renderer does it for its own instance: too late for this one, which would have the overlays in.)
    if (const char* const asked = std::getenv("QILIN_VULKAN_LAYERS"); asked && std::string_view(asked) == "off") leave_out_overlays();
    scale_ourselves();
    try {
        if (!worker().joinable()) worker() = std::thread(load);
    } catch (const std::system_error&) {  // no thread to be had: the renderer loads it
    }
}
void DriverAhead::wait() {
    if (worker().joinable()) worker().join();
}

}  // namespace qilin::gfx

#else

namespace qilin::gfx {
DriverAhead::DriverAhead() = default;
void DriverAhead::wait() {}
}  // namespace qilin::gfx

#endif
