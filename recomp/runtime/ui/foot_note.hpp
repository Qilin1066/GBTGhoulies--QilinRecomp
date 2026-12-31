// What the settings menu says at its foot: why it opened by itself (another
// window in front, a controller gone), and the last thing said since. Apart, so
// that neither takes the other away: a hot phone's message, or the one about a
// settings file that can't be written, wiped the reason or was wiped by it.
#pragma once

#include <string>
#include <utility>

namespace qilin::ui {

class FootNote {
public:
    FootNote& operator=(std::string said) { return said_ = std::move(said), *this; }
    void paused(std::string why) { paused_ = std::move(why); }
    void clear() { said_.clear(); }  // what was said last; the reason stays
    void clear_all() { said_.clear(), paused_.clear(); }  // the page turned, or the menu closed
    std::string shown() const { return paused_.empty() || said_.empty() ? paused_ + said_ : paused_ + "\n" + said_; }

private:
    std::string said_, paused_;
};

}  // namespace qilin::ui
