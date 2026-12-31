#include "phone.hpp"

#include <SDL3/SDL.h>

#include <atomic>

#if defined(__ANDROID__)
#include <jni.h>
#endif

namespace qilin::platform {
namespace {
std::atomic<bool> g_hot{false}, g_new_surface{false};
}

uint32_t phone_event_type() {
    static const uint32_t type = SDL_RegisterEvents(1);
    return type;
}

void push_phone_event(PhoneEvent what) {
    if (what == PhoneEvent::Surface) return g_new_surface.store(true);  // (the thread that draws asks, not the one that takes events)
    if (what == PhoneEvent::Hot || what == PhoneEvent::Cool) g_hot.store(what == PhoneEvent::Hot, std::memory_order_relaxed);
    SDL_Event e{};
    e.type = phone_event_type();
    e.user.code = Sint32(what);
    if (e.type) SDL_PushEvent(&e);  // (refused before SDL has started: there's no game to pause yet)
}

bool take_new_surface() { return g_new_surface.exchange(false); }
bool phone_hot() { return g_hot.load(std::memory_order_relaxed); }

void tell_phone(PhoneMessage what, int value) {
#if defined(__ANDROID__)
    SDL_SendAndroidMessage(uint32_t(what), value);
#else
    (void)what, (void)value;
#endif
}

}  // namespace qilin::platform

#if defined(__ANDROID__)
extern "C" JNIEXPORT void JNICALL Java_io_github_qilin1066_ghoulies_GameActivity_nativeTell(JNIEnv*, jclass, jint what) {
    if (what >= 0 && what <= jint(qilin::platform::PhoneEvent::Surface)) qilin::platform::push_phone_event(qilin::platform::PhoneEvent(what));
}
#endif
