// Back and Start belong to the same controller and trigger once per press.
#pragma once

#include <cstdint>
#include <map>

namespace qilin {

class MenuShortcut {
public:
    bool button(uint32_t id, bool start, bool down, bool menu_open, bool allowed) {
        const unsigned bit = start ? kStart : kBack;
        if (!down) {
            const auto at = held_.find(id);
            // Focus loss can clear the chord before SDL delivers the release.
            // Only a release paired with a tracked press can rearm it.
            if (at != held_.end() && (at->second & bit)) {
                at->second &= ~(bit | kHandled);
                if (at->second == 0) held_.erase(at);
            }
            return false;
        }

        auto& held = held_[id];
        if (held & bit) return false;
        held |= bit;
        if (held & kHandled) return false;
        if (!allowed) {
            held |= kHandled;
            return false;
        }
        if (held != (kBack | kStart) && !(menu_open && start)) return false;
        held |= kHandled;
        return true;
    }

    // Asked every frame while it may open the menu: whether Back has been held
    // alone for `ms` on some controller. True once for each press of it.
    bool back_held(uint64_t now, uint64_t ms) {
        std::erase_if(since_, [&](const auto& s) {
            const auto at = held_.find(s.first);
            return at == held_.end() || at->second != kBack;
        });
        for (auto& [id, held] : held_) {
            if (held != kBack) continue;
            if (now - since_.try_emplace(id, now).first->second < ms) continue;
            held |= kHandled;
            return true;
        }
        return false;
    }

    void remove(uint32_t id) { held_.erase(id); }
    void clear() { held_.clear(); }

private:
    static constexpr unsigned kBack = 1;
    static constexpr unsigned kStart = 2;
    static constexpr unsigned kHandled = 4;
    std::map<uint32_t, unsigned> held_;
    std::map<uint32_t, uint64_t> since_;  // Back alone, as back_held first saw it
};

}  // namespace qilin
