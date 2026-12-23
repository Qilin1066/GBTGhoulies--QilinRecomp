// The render thread's batches, done with and kept for the next ones
// (threaded_renderer.cpp): their memory is as large as the largest frame each
// has carried. A frame is a dozen batches or more, and the first of a scene
// carries 16 MB in one of them; whichever batch it was kept that much, so over
// an evening of scenes every one of them came to (33 MB more every two scenes in a
// measured run). Those used last are given first, and past `most` bytes in all
// the ones unused longest go.
#pragma once

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace qilin::gfx {

template <class Batch>  // Batch::held(): the bytes it keeps
class SpareBatches {
public:
    explicit SpareBatches(size_t most) : most_(most) {}
    std::unique_ptr<Batch> take() {
        if (kept_.empty()) return nullptr;
        Kept k = std::move(kept_.back());
        kept_.pop_back();
        held_ -= k.bytes;
        return std::move(k.batch);
    }
    // Those to be freed go to `gone`, for the caller to free without its lock.
    void give(std::unique_ptr<Batch> b, std::vector<std::unique_ptr<Batch>>& gone) {
        const size_t bytes = b->held();
        held_ += bytes;
        kept_.push_back({std::move(b), bytes});
        size_t n = 0;
        for (; held_ > most_ && n + 1 < kept_.size(); ++n) held_ -= kept_[n].bytes, gone.push_back(std::move(kept_[n].batch));
        kept_.erase(kept_.begin(), kept_.begin() + std::ptrdiff_t(n));
    }
    size_t held() const { return held_; }
    size_t size() const { return kept_.size(); }

private:
    struct Kept {
        std::unique_ptr<Batch> batch;
        size_t bytes = 0;
    };
    std::vector<Kept> kept_;  // the one used last at the end
    size_t held_ = 0, most_;
};

}  // namespace qilin::gfx
