// Memory made ready while the storybook is up (ready_bytes.hpp).
#include "ready_bytes.hpp"
#include "short_memory.hpp"
#include "threads.hpp"

#include <new>
#include <system_error>
#include <utility>

namespace qilin::host {

ReadyBytes::~ReadyBytes() {
    wanted_ = false;
    if (thread_.joinable()) thread_.join();
}

void ReadyBytes::ask() {
    wanted_ = true;
    if (making_ || ready() >= kBlocks) return;
    if (thread_.joinable()) thread_.join();  // (over already)
    making_ = true;
    try {
        thread_ = std::thread([this] {
            name_thread("ready memory");
            helper_thread();
            while (wanted_ && ready() < kBlocks) {
                Block b([] {
                    const MayFail ahead;
                    return new (std::nothrow) uint8_t[kBlock];
                }());
                if (!b) break;
                constexpr size_t kPage = 4096;  // (the smallest: larger ones are touched more than once)
                for (size_t at = 0; at < kBlock; at += kPage) const_cast<volatile uint8_t*>(b.get())[at] = 0;
                std::lock_guard<std::mutex> hold(lock_);
                blocks_.push_back(std::move(b));
            }
            making_ = false;
        });
    } catch (const std::system_error&) {
        making_ = false;  // (no thread to be had: the copies go into new memory, as they did)
    }
}

std::shared_ptr<uint8_t[]> ReadyBytes::take(size_t bytes) {
    if (!bytes || bytes > kBlock / 2) return nullptr;
    bytes = (bytes + 63) & ~size_t(63);
    std::lock_guard<std::mutex> hold(lock_);
    if (!current_ || kBlock - used_ < bytes) {
        if (blocks_.empty()) return nullptr;
        current_ = std::move(blocks_.back()), used_ = 0;
        blocks_.pop_back();
    }
    uint8_t* const at = current_.get() + used_;
    used_ += bytes;
    return {current_, at};
}

bool ReadyBytes::drop() {
    wanted_ = false;
    Block going;  // (given back once the lock is)
    std::lock_guard<std::mutex> hold(lock_);
    if (!blocks_.empty()) going = std::move(blocks_.back()), blocks_.pop_back();
    else going = std::exchange(current_, nullptr), used_ = 0;
    return going != nullptr || making_;
}

size_t ReadyBytes::ready() {
    std::lock_guard<std::mutex> hold(lock_);
    return blocks_.size();
}

}  // namespace qilin::host
