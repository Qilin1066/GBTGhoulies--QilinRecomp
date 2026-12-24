// Where the player left the game's window: its place, size and whether it was
// maximised, kept in a small file of its own in the data folder (window.txt)
// so the next start opens it there. Not in ghoulies.ini: that is the player's
// to edit, and is written as the menu saves it.
//
// What was saved may not fit what's there now (a monitor unplugged or set to
// another resolution or scaling, a window left hanging off the screen):
// fit_place gives a place whose title bar can be reached. Plain arithmetic,
// without SDL, so it can be checked without a screen.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <vector>

namespace qilin::platform {

struct PlaceRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool operator==(const PlaceRect&) const = default;
};
struct WindowPlace {
    PlaceRect rect;  // the picture's part of the window (without title bar and borders), when neither maximised nor full screen
    bool maximized = false;
    bool operator==(const WindowPlace&) const = default;
};

inline std::string place_text(const WindowPlace& p) {
    char line[96];
    std::snprintf(line, sizeof line, "%d %d %d %d %s\n", p.rect.x, p.rect.y, p.rect.w, p.rect.h, p.maximized ? "maximised" : "normal");
    return line;
}

// Nothing for a file that isn't one of these, or whose numbers no window has.
inline std::optional<WindowPlace> parse_place(const std::string& text) {
    WindowPlace p;
    std::string kind;
    std::istringstream in(text);
    if (!(in >> p.rect.x >> p.rect.y >> p.rect.w >> p.rect.h >> kind)) return {};
    if (kind != "normal" && kind != "maximised") return {};
    if (p.rect.w < 160 || p.rect.h < 120 || p.rect.w > 32768 || p.rect.h > 32768) return {};
    if (std::abs(p.rect.x) > 200000 || std::abs(p.rect.y) > 200000) return {};
    p.maximized = kind == "maximised";
    return p;
}

inline int64_t shared_area(const PlaceRect& a, const PlaceRect& b) {
    const int64_t w = int64_t(std::min(a.x + a.w, b.x + b.w)) - std::max(a.x, b.x);
    const int64_t h = int64_t(std::min(a.y + a.h, b.y + b.h)) - std::max(a.y, b.y);
    return w > 0 && h > 0 ? w * h : 0;
}

// `r` in the middle of `area`, made smaller (keeping its shape) if it doesn't fit.
inline PlaceRect centred(PlaceRect r, const PlaceRect& area) {
    const double fit = std::min({1.0, double(area.w) / r.w, double(area.h) / r.h});
    r.w = std::max(1, int(r.w * fit)), r.h = std::max(1, int(r.h * fit));
    r.x = area.x + (area.w - r.w) / 2, r.y = area.y + (area.h - r.h) / 2;
    return r;
}

// ... with its title bar, `title` high, on it too.
inline PlaceRect centred_below(PlaceRect r, const PlaceRect& area, int title) {
    title = std::clamp(title, 0, area.h / 2);
    return centred(r, {area.x, area.y + title, area.w, area.h - title});
}

// The area (of the screens' usable ones) a window is most on, or -1: none.
inline int screen_of(const PlaceRect& r, std::span<const PlaceRect> areas) {
    int best = -1;
    int64_t most = 0;
    for (size_t i = 0; i < areas.size(); ++i)
        if (const int64_t s = shared_area(r, areas[i]); s > most) best = int(i), most = s;
    return best;
}

// A saved window for the screens there are now (`areas`: the usable part of
// each, the main one first; at least one). As it was where it's whole and its
// title bar is on a screen, across two of them too. Else kept near where it
// was on the screen it was most on, no larger than that, a piece of its title
// bar in reach; or in the middle of the main screen when its own has gone.
inline PlaceRect fit_place(const PlaceRect& saved, std::span<const PlaceRect> areas) {
    constexpr int kTitle = 32, kGrip = 100;  // the title bar's height, about, and how much of its width can be taken hold of
    int64_t shown = 0, title = 0;
    for (const PlaceRect& a : areas) {
        shown += shared_area(saved, a);
        title += shared_area({saved.x, saved.y - kTitle / 2, saved.w, kTitle / 2}, a);
    }
    if (shown >= int64_t(saved.w) * saved.h && title >= int64_t(kGrip) * (kTitle / 2)) return saved;
    const int on = screen_of(saved, areas);
    if (on < 0) return centred(saved, areas[0]);
    const PlaceRect& a = areas[size_t(on)];
    const PlaceRect below{a.x, a.y + kTitle, a.w, std::max(1, a.h - kTitle)};  // room for the title bar
    PlaceRect r = centred(saved, below);
    if (r.w != saved.w || r.h != saved.h) {  // it was larger than this screen: all of it on the screen
        r.x = std::clamp(saved.x, below.x, below.x + below.w - r.w);
        r.y = std::clamp(saved.y, below.y, below.y + below.h - r.h);
        return r;
    }
    const int grip = std::min({kGrip, r.w, below.w});
    r.x = std::clamp(saved.x, below.x + grip - r.w, below.x + below.w - grip);
    r.y = std::clamp(saved.y, below.y, below.y + below.h - 1);
    return r;
}

// The screen a full-screen window belongs on. A monitor switched off or
// asleep is gone for the system (over DisplayPort), which moves the window to
// another, a headset's or a remote desktop's among them, and leaves it there
// when the monitor is back: the game was then on a screen nobody looked at,
// and its place was kept there for the next start.
class HomeScreen {
public:
    struct Screen {
        uint32_t id = 0;  // SDL's: another one when it comes back
        std::string name;
    };
    // The screens there are, and the one the window is on. `whole`: in full
    // screen (a window's own place the system brings back). Returns the one of `screens` to go back to, or -1.
    int look(std::span<const Screen> screens, uint32_t on, bool whole) {
        const auto at = std::ranges::find(screens, on, &Screen::id);
        if (at == screens.end()) return -1;  // between two states: at the next look
        const auto settle = [&] {
            home_ = *at, away_on_ = 0;
            others_.clear();
            for (const Screen& s : screens)
                if (s.id != on) others_.push_back(s.id);
            return -1;
        };
        // Its own come back: of its name, and not another of the same model that was beside it all along.
        const auto own = [&](const Screen& s) { return s.name == home_.name && std::ranges::find(others_, s.id) == others_.end(); };
        const auto there = [&](uint32_t id) { return std::ranges::find(screens, id, &Screen::id) != screens.end(); };
        // Never moved, or moved by the player: from a screen that is still there.
        if (!whole || !home_.id || on == home_.id || there(home_.id)) return settle();
        if (away_on_ && on != away_on_ && there(away_on_)) return settle();
        away_on_ = on;
        if (home_.name.empty()) return -1;
        if (own(*at)) return settle();  // back, and the window with it
        const auto back = std::ranges::find_if(screens, own);
        return back == screens.end() ? -1 : int(back - screens.begin());
    }
    bool away() const { return away_on_ != 0; }
    const std::string& name() const { return home_.name; }

private:
    Screen home_;
    std::vector<uint32_t> others_;  // the screens beside it as the window was last there
    uint32_t away_on_ = 0;  // where the system put it meanwhile
};

// Whether a refresh rate shows 60 frames a second evenly: a whole multiple of 60 Hz, or of 59.94.
inline bool even_refresh(double hz) {
    for (int k = 1; k <= 8; ++k)
        if (const double each = hz / k; (each >= 59.7 && each <= 60.3) || (each >= 59.64 && each <= 60.24)) return true;
    return false;
}

}  // namespace qilin::platform
