// Memory made ready while the storybook is up, for a scene's first frame.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace qilin::host {

// Memory for the copies a scene's first frame keeps of its textures (4 to 9
// MB), its pages touched already: the system gives a page only when it is
// first written, a fault for each, which was three quarters of the copies'
// time. Made by a thread of its own each time it is asked for, gone when it
// is done. What is taken from a block keeps all of the block, so what lies in
// one should come and go together, as a scene's textures do.
class ReadyBytes {
public:
    static constexpr size_t kBlock = size_t(2) << 20, kBlocks = 6;
    ReadyBytes() = default;
    ReadyBytes(const ReadyBytes&) = delete;
    ReadyBytes& operator=(const ReadyBytes&) = delete;
    ~ReadyBytes();
    void ask();  // makes blocks until kBlocks are ready, in the background
    // `bytes` of them, not cleared; null where none are ready (or for more than half a block).
    std::shared_ptr<uint8_t[]> take(size_t bytes);
    // One of the blocks left goes back to the system (a tenth of a
    // millisecond or so each, so not all in one frame); false: none were left.
    bool drop();
    size_t ready();  // blocks not begun yet

private:
    using Block = std::shared_ptr<uint8_t[]>;
    std::mutex lock_;  // over the blocks
    std::vector<Block> blocks_;
    Block current_;
    size_t used_ = 0;                  // of current_
    std::atomic<bool> wanted_{false};  // cleared: the thread stops
    std::atomic<bool> making_{false};
    std::thread thread_;  // the game's thread alone starts and joins it
};

}  // namespace qilin::host
