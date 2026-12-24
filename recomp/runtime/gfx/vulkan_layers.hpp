// Which Vulkan layers are other programs', and keeping them out of the game.
#pragma once

#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <string_view>

namespace qilin::gfx {

// Other programs' implicit layers: overlays, recorders and shader caches that
// load into every Vulkan program (by their names' starts, any case), and the
// switches their makers give to keep them out of one (older loaders don't
// know VK_LOADER_LAYERS_DISABLE).
inline constexpr const char* kOverlayLayers[] = {
    "VK_LAYER_VALVE_steam_overlay", "VK_LAYER_VALVE_steam_fossilize", "VK_LAYER_OBS_HOOK",        "VK_LAYER_RTSS",
    "VK_LAYER_OW_OVERLAY",          "VK_LAYER_OW_OBS_HOOK",           "VK_LAYER_bandicam_helper", "VK_LAYER_reshade",
    "VK_LAYER_EOS_Overlay",         "VK_LAYER_MANGOHUD_overlay",
};
inline constexpr const char* kOverlaySwitches[] = {
    "DISABLE_VK_LAYER_VALVE_steam_overlay_1", "DISABLE_VK_LAYER_VALVE_steam_fossilize_1", "DISABLE_VULKAN_OBS_CAPTURE",
    "DISABLE_RTSS_LAYER", "DISABLE_MANGOHUD",
};
inline bool overlay_layer(std::string_view name) {
    const auto low = [](char c) { return std::tolower(static_cast<unsigned char>(c)); };
    for (const std::string_view start : kOverlayLayers) {
        if (name.size() < start.size()) continue;
        bool same = true;
        for (size_t i = 0; i < start.size() && same; ++i) same = low(name[i]) == low(start[i]);
        if (same) return true;
    }
    return false;
}
// The loader's filter (1.3.234 and later) with those added to what it has: each name's start with a star after it.
inline std::string without_overlays(std::string filter) {
    for (const char* start : kOverlayLayers) {
        if (!filter.empty()) filter += ',';
        filter += start;
        filter += '*';
    }
    return filter;
}
// Those programs kept out of this one, from the next instance on. (On the main thread, before others read the environment.)
inline void leave_out_overlays() {
    const auto set = [](const char* name, const char* value) {
#if defined(_WIN32)
        _putenv_s(name, value);  // (the C library's copy and the process's, which the loader reads)
#else
        setenv(name, value, 1);
#endif
    };
    const char* const filter = std::getenv("VK_LOADER_LAYERS_DISABLE");
    set("VK_LOADER_LAYERS_DISABLE", without_overlays(filter ? filter : "").c_str());
    for (const char* name : kOverlaySwitches) set(name, "1");
}

}  // namespace qilin::gfx
