// Whether an event is worth drawing the settings menu again for. The menu is
// redrawn as often as the screen shows pictures while something goes on in it,
// and a few times a second while nothing does: a controller lying on the table
// sends events all the same.
#pragma once

#include <SDL3/SDL_events.h>

namespace qilin::ui {

// `sticks`: a small push counts too (the page that shows the sticks).
inline bool stirs(const SDL_Event& e, bool sticks) {
    switch (e.type) {
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: return sticks || e.gaxis.value > 6000 || e.gaxis.value < -6000;
        case SDL_EVENT_JOYSTICK_AXIS_MOTION:
        case SDL_EVENT_JOYSTICK_UPDATE_COMPLETE:
        case SDL_EVENT_JOYSTICK_BATTERY_UPDATED:
        case SDL_EVENT_GAMEPAD_UPDATE_COMPLETE:
        case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
        case SDL_EVENT_SENSOR_UPDATE: return false;
        default: return true;
    }
}

}  // namespace qilin::ui
