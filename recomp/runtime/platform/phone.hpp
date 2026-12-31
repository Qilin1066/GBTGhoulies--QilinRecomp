// What a phone or tablet tells the game beside SDL's events (a call, the
// headphones unplugged, the device too hot), and what the game tells
// Android's side of the app (GameActivity.java). On a desktop nothing is
// ever told, either way.
#pragma once

#include <cstdint>

namespace qilin::platform {

// By the numbers GameActivity.java gives nativeTell: keep them the same.
enum class PhoneEvent : int32_t {
    Pause = 0,       // the app's own wish (the on-screen controls are being arranged)
    Call = 1,        // a call rings or has begun (iPadOS: that, an alarm or another app took the sound)
    Headphones = 2,  // unplugged or out of reach: the sound would go on aloud
    Hot = 3,         // the device slows itself down against heat
    Cool = 4,        // ... no longer
    Surface = 5,     // the window has another surface to draw on (take_new_surface; not an SDL event)
};
// The type of the SDL event that brings one (its number in user.code), so it
// arrives with the others, on the thread that takes them.
uint32_t phone_event_type();
void push_phone_event(PhoneEvent what);  // from any thread
bool take_new_surface();                 // whether a Surface came since the last call; from any thread
bool phone_hot();                        // the last of Hot and Cool said

// By the numbers GameActivity.java takes in onUnhandledMessage.
enum class PhoneMessage : uint32_t {
    Menu = 0x8001,       // the settings menu: 1 opened, 0 closed (it is worked by touch: the controls make way)
    FrameRate = 0x8002,  // the most frames a second there will be, for the screen's own rate; 0: as many as it shows
    Arrange = 0x8003,    // the player wants to arrange the on-screen controls
    Started = 0x8004,    // the runtime is about to draw its first frame
};
void tell_phone(PhoneMessage what, int value = 0);

}  // namespace qilin::platform
