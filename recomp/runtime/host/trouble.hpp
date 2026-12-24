// What a report of a stop, a crash or a freeze says besides the fault
// itself: how far the run was, the game's own calls that led there and the
// last things that happened. Everything describe_* and trouble_report use
// is written so that a fault handler can call it: no locks, no allocation.
//
// Runtime code: no std::format.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace qilin::rt {
struct Context;
}

namespace qilin::host {

// Something worth knowing in a report (a file first read, a save
// written, a setting changed, a long frame), with when: the last kEvents are kept in
// memory and said by trouble_report. From any thread; `what` and `detail`
// are cut to fit a line. No private paths: reports are shared.
inline constexpr size_t kEvents = 40;
void note_event(std::string_view what, std::string_view detail = {});

// The replacement the game called last (rt::call_unlifted): what a frozen
// or crashed game was asking of the runtime.
inline std::atomic<const char*> g_last_call{nullptr};
// The lifted function a guest code address is in: its start, or 0. Set by
// run.cpp, which is linked with the generated code.
inline uint32_t (*g_guest_function_at)(uint32_t address) = nullptr;
// The host thread's name (name_thread), for a crash outside the game's threads.
inline thread_local const char* t_thread_name = nullptr;

// The names of the mods in use (mods.cpp, as the game starts), so that their
// faults aren't taken for the game's or the runtime's.
inline char g_mods_in_use[160] = "";

// Lines into `out` (at most `size` bytes; the count written).
// The frames shown, the disc file opened last, the last call to the runtime.
size_t describe_run(char* out, size_t size);
// The game's calls, innermost first: the return addresses on the guest
// stack from `esp` to `base` (0: as far as looks sensible), each checked to
// follow a call instruction. One an earlier call left behind can be among them.
size_t describe_calls(char* out, size_t size, const rt::Context& c, uint32_t esp, uint32_t base);
size_t describe_events(char* out, size_t size);
// All three for the calling thread, in a buffer of the function's own.
std::string_view trouble_report();

// A sentence for the player about something that went wrong outside the
// game's own messages, shown over the next frame. Constant strings (they are
// translated as the menu's are).
enum class Notice : int { None, SaveFailed, SaveWaits, SaveWritten, DiscGone, ImageFailed, Mods };
inline std::atomic<Notice> g_notice{Notice::None};

}  // namespace qilin::host
