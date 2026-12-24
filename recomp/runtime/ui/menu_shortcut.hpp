// Back and Start belong to the same controller and trigger once per press.
//
// Neither button of the pair reaches the game on its way to the menu: the
// first one pressed is kept from the game for kChordMs (game_buttons), and if
// the other follows in that time the menu opens and the game never saw
// either; otherwise it reaches the game late by that much (a tap shorter than
// that is still delivered, for kTapMs). Once the shortcut has fired, both stay
// hidden from the game until each is let go. button()'s now_ms and
// game_buttons() are optional: without them it only opens the menu.
// The menu's thread and the game's both ask: hence the lock.
#pragma once

#include <cstdint>
#include <map>
#include <mutex>

namespace qilin {

class MenuShortcut {
public:
    static constexpr unsigned kBack = 1;
    static constexpr unsigned kStart = 2;
    static constexpr uint64_t kChordMs = 150;  // the second button's time to join the first
    static constexpr uint64_t kTapMs = 100;    // how long a held-back tap is shown to the game

    bool button(uint32_t id, bool start, bool down, bool menu_open, bool allowed, uint64_t now_ms = 0) {
        const std::lock_guard hold(lock_);
        const unsigned bit = start ? kStart : kBack;
        if (!down) {
            if (const auto seen = seen_.find(id); seen != seen_.end()) seen->second &= ~bit;
            const auto at = held_.find(id);
            // Focus loss can clear the chord before SDL delivers the release.
            // Only a release paired with a tracked press can rearm it.
            if (at != held_.end() && (at->second.held & bit)) {
                State& s = at->second;
                s.held &= ~(bit | kHandled);
                s.swallow &= ~bit;
                if (s.pending & bit) {
                    // Let go before the other button came: the game still gets its press.
                    s.pending &= ~bit;
                    s.tap |= bit;
                    s.tap_until = now_ms + kTapMs;
                }
                if (s.held == 0 && s.tap == 0) held_.erase(at);
            }
            return false;
        }

        State& s = held_[id];
        if (s.held & bit) return false;
        s.held |= bit;
        if (s.held & kHandled) return false;
        if (!allowed) {
            s.held |= kHandled;
            return false;
        }
        if (s.held != (kBack | kStart) && !(menu_open && start)) {
            // The first of the pair: held back for a moment. (Not one the game
            // has seen down already, between the controller's own state and this
            // event: gone and back again, it would be pressed twice.)
            if (const auto seen = seen_.find(id); !menu_open && s.held == bit && !(seen != seen_.end() && (seen->second & bit))) {
                s.pending = bit;
                s.since = now_ms;
            }
            return false;
        }
        s.held |= kHandled;
        s.swallow |= s.held & (kBack | kStart);
        s.pending = 0;
        s.tap = 0;
        return true;
    }

    // What the game may see of this controller's Back and Start (`physical`,
    // kBack and kStart bits as held now) at `now_ms`. `waits`: those that can
    // be held back; one the player gave another control isn't, as it may be
    // one where a moment counts.
    unsigned game_buttons(uint32_t id, unsigned physical, uint64_t now_ms, unsigned waits = kBack | kStart) {
        const std::lock_guard hold(lock_);
        unsigned shown = physical;
        if (const auto at = held_.find(id); at != held_.end()) {
            State& s = at->second;
            s.pending &= waits;
            s.tap &= waits;
            shown &= ~s.swallow;
            if (s.pending && now_ms - s.since < kChordMs) shown &= ~s.pending;
            else s.pending = 0;
            if (s.tap && now_ms < s.tap_until) shown |= s.tap;
            else s.tap = 0;
            if ((s.held & (kBack | kStart)) == 0 && s.tap == 0) held_.erase(at);
        }
        if (shown) seen_[id] = shown;
        else seen_.erase(id);
        return shown;
    }

    // Asked every frame while it may open the menu: whether Back has been held
    // alone for `ms` on some controller. True once for each press of it.
    bool back_held(uint64_t now, uint64_t ms) {
        const std::lock_guard hold(lock_);
        std::erase_if(since_, [&](const auto& s) {
            const auto at = held_.find(s.first);
            return at == held_.end() || at->second.held != kBack;
        });
        for (auto& [id, s] : held_) {
            if (s.held != kBack) continue;
            if (now - since_.try_emplace(id, now).first->second < ms) continue;
            s.held |= kHandled;
            s.swallow |= kBack;
            s.pending = s.tap = 0;
            return true;
        }
        return false;
    }

    void remove(uint32_t id) {
        const std::lock_guard hold(lock_);
        held_.erase(id);
        seen_.erase(id);
    }
    void clear() {
        const std::lock_guard hold(lock_);
        held_.clear();
        seen_.clear();
    }

private:
    static constexpr unsigned kHandled = 4;
    struct State {
        unsigned held = 0;     // kBack, kStart, kHandled
        unsigned swallow = 0;  // pressed for the shortcut: hidden from the game until let go
        unsigned pending = 0;  // the pair's first button, hidden until kChordMs after `since`
        unsigned tap = 0;      // a pending button let go early: shown until `tap_until`
        uint64_t since = 0, tap_until = 0;
    };
    std::mutex lock_;
    std::map<uint32_t, State> held_;
    std::map<uint32_t, unsigned> seen_;   // what game_buttons last showed, where that was anything
    std::map<uint32_t, uint64_t> since_;  // Back alone, as back_held first saw it
};

}  // namespace qilin
