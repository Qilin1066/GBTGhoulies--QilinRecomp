// The render thread (make_threaded, gfx.hpp): the renderer's work on a
// thread of its own, so the game's thread only translates its Direct3D calls
// and moves on (docs/graphics.md, "The render thread").
//
// Calls that change what's drawn go into a queue, in order, with copies of
// what they point to (a draw's vertices, indices and uniforms live in buffers
// the next draw reuses, or in guest memory the game may write before the
// render thread gets to them). The render thread takes the queue in batches
// and makes the calls on the renderer itself. Calls that answer with
// something the renderer has to look at (reading pixels back, the counts)
// wait until the queue is empty and the render thread idle, then call the
// renderer on this thread, so the renderer never runs on two threads at once
// (the vertex arena excepted: Renderer::arena_alloc). Ids for textures and targets
// are this side's own, given at once, and the render thread keeps what each
// became.
//
// The game's thread runs at most one frame ahead: a present waits until the
// one before it is done, or, with the setting for the shortest delay, while
// frames would pile up otherwise, until it is done itself (short_queue.hpp).
#include "gfx.hpp"

#include "device_lost.hpp"
#include "nv2a_shaders.hpp"
#include "pipeline_recipe.hpp"
#include "sent_messages.hpp"
#include "spare_batches.hpp"
#include "texture.hpp"
#include "vsh.hpp"
#include "qilin/host/thread_priority.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace qilin::gfx {
namespace {

std::atomic<void*> g_render_thread{nullptr};

constexpr size_t kNone = SIZE_MAX;
// A batch goes to the render thread after this many draws (and at every
// present), so it starts on a frame before the game has finished it.
constexpr uint32_t kBatchDraws = 32;
// After this many where the render thread waits for one: waking it is a
// system call, a fiftieth of the game's thread at 30 to 40 a frame, and it
// waits because it is the faster of the two.
constexpr uint32_t kWakingDraws = 96;
// The most vertices a draw is extended to (Renderer::extend): an eighth of
// what one buffer of the vertex planes holds.
constexpr uint32_t kMostExtended = 1u << 14;
// The most batches waiting: past it the game's thread waits (a loading screen
// drawing without presenting).
constexpr size_t kMostQueued = 64;
// Texels wait for the render thread too: a batch goes at this many bytes of
// them, and the game's thread waits while more than the most are queued (a
// loading screen's textures, or a texture pack's, tens of megabytes each:
// 64 batches of 32 were no bound on the memory).
constexpr size_t kBatchTexels = size_t(32) << 20, kMostTexels = size_t(256) << 20;
// What the batches done with may keep (spare_batches.hpp): a megabyte, the
// least, for each of kMostQueued, and room for a few large ones.
constexpr size_t kMostSpare = size_t(96) << 20;
// The longest a present waits until it is done itself (Renderer::keeps_short):
// past it the game goes on a frame ahead, as it does without that.
constexpr auto kOwnPresentWait = std::chrono::milliseconds(100);
// The most vertices arena_alloc gives in one piece (renderer.cpp's segment).
constexpr size_t kMostInArena = size_t(1) << 17;

// Bytes copied for the render thread, each piece 16-byte aligned, the memory
// kept from batch to batch (not cleared: every byte used is written). In
// blocks, each as large as all before it (8 MB at the most, unless one piece
// needs more): what is there stays where it is as more comes. One piece of
// memory made twice as large and copied over, again and again, was a fifth of
// a large room's first frame. An offset is a block and a place in it.
class Bytes {
public:
    size_t put(const void* src, size_t n) {
        size_t offset = 0;
        std::byte* const to = take(n, &offset);
        if (n) std::memcpy(to, src, n);
        return offset;
    }
    // n bytes, aligned, left as they are for the caller to fill.
    std::byte* take(size_t n, size_t* offset) {
        size_t at = (size_ + 15) & ~size_t(15);
        if (blocks_.empty() || at + n > blocks_[block_].bytes) next(n), at = 0;
        size_ = at + n;
        *offset = block_ << kPlaceBits | at;
        return blocks_[block_].p.get() + at;
    }
    const std::byte* at(size_t offset) const { return blocks_[offset >> kPlaceBits].p.get() + (offset & kPlace); }
    std::byte* at(size_t offset) { return blocks_[offset >> kPlaceBits].p.get() + (offset & kPlace); }
    void clear() { block_ = size_ = 0; }
    size_t held() const { return held_; }

private:
    static constexpr uint32_t kPlaceBits = 40;
    static constexpr size_t kPlace = (size_t(1) << kPlaceBits) - 1;
    static constexpr size_t kLeast = size_t(1) << 20, kMost = size_t(8) << 20;
    struct Block {
        std::unique_ptr<std::byte[]> p;
        size_t bytes = 0;
    };
    // The next block of at least n bytes: one kept from before, or a new one in its place.
    void next(size_t n) {
        if (!blocks_.empty()) ++block_;
        size_ = 0;
        if (block_ < blocks_.size() && blocks_[block_].bytes >= n) return;
        const size_t bytes = std::max(n, std::clamp(held_, kLeast, kMost));
        blocks_.insert(blocks_.begin() + std::ptrdiff_t(block_), Block{std::unique_ptr<std::byte[]>(new std::byte[bytes]), bytes});
        held_ += bytes;
    }
    std::vector<Block> blocks_;
    size_t block_ = 0, size_ = 0;  // the block being filled, and what of it is
    size_t held_ = 0;
};

enum class Op : uint8_t {
    Clear, Present, PresentUnseen, PresentAgain, ShowFront, SetPicture, SetAnisotropy, SetOverlay, WriteFrameBuffer, WriteFrameBufferRect,
    SetGammaRamp, CreateTexture, UpdateTexture, DestroyTexture, ArenaFree, Draw, CreateRenderTarget, CreateDepthTarget,
    SetRenderTarget, SetTargetScale, PackDepth, WriteRenderTarget, CopyFrameToTarget, EndScene, SceneEffects, Narrow, Prepare, TryRefused
};
struct Cmd {
    Op op;
    uint32_t a = 0, b = 0, c = 0, d = 0;
    size_t at = 0, at2 = 0;  // into the batch's bytes, or its lists
};
struct ClearArgs {
    float rgba[4];
    float depth;
};
// A draw as queued: the command, its pointers made offsets into the batch's
// bytes (kNone: as it was, or none).
struct DrawRec {
    explicit DrawRec(const DrawCmd& c) : cmd(c) {}
    DrawCmd cmd;
    uint32_t copied = 0;    // bit n: attributes[n] is set
    size_t attributes[16];  // (only those written)
    size_t indices = kNone, indices_u16 = kNone, vs_uniforms = kNone, vs_uniforms_before = kNone, fs_uniforms = kNone;
    uint32_t vertex_room = 0, index_room = 0;  // how many there is room for where they are (extend; 0: only its own)
};

struct Batch {
    std::vector<Cmd> cmds;
    Bytes bytes;
    std::vector<DrawRec> draws;
    std::vector<TextureData> textures;
    std::vector<Image> images;
    std::vector<std::vector<Renderer::CopyRegion>> regions;
    std::vector<std::function<void(const OverlayPass&)>> overlays;
    uint32_t presents = 0, draw_count = 0;
    size_t texels = 0;       // bytes in textures and images
    // The last uniforms copied, in bytes (a draw with the same takes them),
    // their numbers (DrawCmd::vs_uniforms_id), and that of the last draw
    // found by comparing to have the same bytes.
    size_t last_fs = kNone, last_vs = kNone;
    uint64_t last_fs_id = 0, last_vs_id = 0, same_fs_id = 0, same_vs_id = 0;
    std::array<uint64_t, 4> last_vs_held{};  // the vec4s copied (a bit each)
    std::array<uint64_t, 4> same_vs_held{};  // and of them, those compared for same_vs_id
    size_t held() const { return bytes.held(); }  // (the lists are small beside it)
    void clear() {
        cmds.clear(), bytes.clear(), draws.clear(), textures.clear(), images.clear(), regions.clear(), overlays.clear();
        presents = draw_count = 0;
        texels = 0;
        last_fs = last_vs = kNone;
    }
};

class ThreadedRenderer final : public Renderer {
public:
    explicit ThreadedRenderer(std::unique_ptr<Renderer> inner) : r_(std::move(inner)) {
        buffers_ = r_->config().back_buffers + 1;
        mirror_card();
        back_ = r_->back_index(), front_ = r_->front_index();
        frames_ = r_->frames_presented();
        resync();
        stats_ = std::getenv("QILIN_DRAW_STATS") != nullptr;
        cur_ = std::make_unique<Batch>();
    }
    // Its thread. False, and `inner` given back, where the system has none to give.
    bool start(std::unique_ptr<Renderer>& inner) {
        try {
            worker_ = std::thread([this] { work(); });
        } catch (const std::system_error&) {
            inner = std::move(r_);
            return false;
        }
        g_render_thread = reinterpret_cast<void*>(worker_.native_handle());
        return true;
    }
    ~ThreadedRenderer() override {
        if (!worker_.joinable()) return;
        submit();
        {
            std::unique_lock<std::mutex> hold(m_);
            stop_ = true;
            to_worker_.notify_one();
            wait_answering(to_producer_, hold, [&] { return ended_; });  // after the queue's last batch
        }
        g_render_thread = nullptr;
        worker_.join();
        if (stats_) print_stats();
    }

    const std::string& device_name() const override { return device_name_; }
    const std::vector<std::string>& cards() const override { return cards_; }
    const Config& config() const override { return lost_ ? config_ : r_->config(); }  // (changed only by set_resolution_scale, which waits)

    void clear(const Rect* rects, uint32_t count, uint32_t flags, const float rgba[4], float depth, uint32_t stencil) override {
        Batch& b = *cur_;
        ClearArgs args{{rgba[0], rgba[1], rgba[2], rgba[3]}, depth};
        Cmd k{Op::Clear, count, flags, stencil};
        k.at = b.bytes.put(&args, sizeof args);
        k.at2 = count ? b.bytes.put(rects, sizeof(Rect) * count) : kNone;
        b.cmds.push_back(k);
    }

    void present() override { flip(Op::Present); }
    void present_unseen() override { flip(Op::PresentUnseen); }
    void flip(Op how) {
        cur_->cmds.push_back({how});
        front_ = back_, back_ = (back_ + 1) % buffers_;
        ++frames_;
        queue_present();
    }
    void present_again() override {
        cur_->cmds.push_back({Op::PresentAgain});
        queue_present();
    }
    void park(bool parked) override {
        direct("park", [&] { r_->park(parked); });
    }
    bool acquire_early() override { return false; }  // (the render thread takes the window's image at the present)
    bool keeps_short() const override { return !lost_ && r_->keeps_short(); }
    uint64_t frames_presented() const override { return frames_; }
    void set_picture(const Picture& p) override {
        picture_ = p;
        Cmd k{Op::SetPicture};
        k.at = cur_->bytes.put(&p, sizeof p);
        cur_->cmds.push_back(k);
    }
    const Picture& picture() const override { return picture_; }
    void end_scene(const SceneEnd& s) override {
        Cmd k{Op::EndScene};
        k.at = cur_->bytes.put(&s, sizeof s);
        cur_->cmds.push_back(k);
    }
    void scene_effects(const SceneEffects& e) override {
        Cmd k{Op::SceneEffects};
        k.at = cur_->bytes.put(&e, sizeof e);
        cur_->cmds.push_back(k);
    }
    void narrow(float left, float right, float strength) override {
        const float values[3] = {left, right, strength};
        Cmd k{Op::Narrow};
        k.at = cur_->bytes.put(values, sizeof values);
        cur_->cmds.push_back(k);
        narrow_ = {left, right, strength};
    }
    void set_anisotropy(uint32_t level) override { cur_->cmds.push_back({Op::SetAnisotropy, anisotropy_ = level}); }
    uint32_t max_anisotropy() const override { return max_anisotropy_; }
    bool overlay(Overlay& out) const override {
        return const_cast<ThreadedRenderer*>(this)->answer("overlay", [&] { return r_->overlay(out); });
    }
    void set_overlay(std::function<void(const OverlayPass& pass)> draw) override {
        cur_->cmds.push_back({Op::SetOverlay, 0, 0, 0, 0, cur_->overlays.size()});
        cur_->overlays.push_back(std::move(draw));
    }
    void finish_overlay() override {
        submit();
        std::unique_lock<std::mutex> hold(m_);
        wait_answering(to_producer_, hold, [&] { return presents_done_ == presents_queued_; });
    }

    uint32_t back_index() const override { return back_; }
    uint32_t front_index() const override { return front_; }
    void flush() override {
        direct("flush", [&] { r_->flush(); });
    }

    Image read_front_buffer() override { return sized(answer("read_front_buffer", [&] { return r_->read_front_buffer(); })); }
    Image read_back_buffer() override { return sized(answer("read_back_buffer", [&] { return r_->read_back_buffer(); })); }
    Image read_front_buffer_full() override { return sized(answer("read_front_buffer_full", [&] { return r_->read_front_buffer_full(); })); }
    Image read_shown(uint32_t width, uint32_t height) override {
        return answer("read_shown", [&] { return r_->read_shown(width, height); });
    }
    Image read_presented(uint32_t width, uint32_t height, uint32_t turn) override {
        return answer("read_presented", [&] { return r_->read_presented(width, height, turn); });
    }
    Image read_frame_buffer(uint32_t index) override { return sized(answer("read_frame_buffer", [&] { return r_->read_frame_buffer(index); })); }
    void write_frame_buffer(uint32_t index, const Image& image) override {
        cur_->cmds.push_back({Op::WriteFrameBuffer, index, 0, 0, 0, cur_->images.size()});
        cur_->images.push_back(image);
        texels_queued(image.rgba.size());
    }
    void write_frame_buffer_rect(uint32_t index, uint32_t x, uint32_t y, const Image& image) override {
        cur_->cmds.push_back({Op::WriteFrameBufferRect, index, x, y, 0, cur_->images.size()});
        cur_->images.push_back(image);
        texels_queued(image.rgba.size());
    }
    void show_front() override {
        cur_->cmds.push_back({Op::ShowFront});
        queue_present();
    }
    void set_gamma_ramp(const uint8_t ramp[3][256]) override {
        Cmd k{Op::SetGammaRamp};
        k.at = cur_->bytes.put(ramp, 3 * 256);
        cur_->cmds.push_back(k);
        std::memcpy(gamma_, ramp, sizeof gamma_), gamma_set_ = true;
    }

    uint32_t create_texture(const TextureData& data) override {
        if (!data.has_complete_data() || !takes(data)) return 0;
        const uint32_t id = next_id_++;
        made_[id] = {Kind::Texture, data.width, data.height};
        cur_->cmds.push_back({Op::CreateTexture, id, 0, 0, 0, cur_->textures.size()});
        cur_->textures.push_back(data);
        texels_queued(data.texels().size());
        return id;
    }
    uint32_t give_texture(uint32_t id, TextureData&& data) override {
        const auto found = made_.find(id);
        const bool known = found != made_.end() && found->second.kind == Kind::Texture;
        if (!data.has_complete_data() || !takes(data)) {
            if (known) destroy_texture(id);
            return 0;
        }
        if (!known) id = next_id_++;
        made_[id] = {Kind::Texture, data.width, data.height};
        cur_->cmds.push_back({known ? Op::UpdateTexture : Op::CreateTexture, id, 0, 0, 0, cur_->textures.size()});
        const size_t bytes = data.texels().size();
        cur_->textures.push_back(std::move(data));
        texels_queued(bytes);
        return id;
    }
    bool takes_blocks() const override { return takes_blocks_; }
    bool takes_bc7() const override { return takes_bc7_; }
    bool gpu_memory(uint32_t* used, uint32_t* allowed) const override {
        std::lock_guard<std::mutex> hold(renewing_);
        return !lost_ && r_->gpu_memory(used, allowed);
    }
    uint32_t picture_memory() const override {
        std::lock_guard<std::mutex> hold(renewing_);
        return lost_ ? 0 : r_->picture_memory();
    }
    void try_refused(uint32_t what) override { cur_->cmds.push_back({Op::TryRefused, what}); }
    bool wide_lines() const override { return wide_lines_; }
    // Another valid shape is made again under the same id on the render
    // thread, as the caller would have done with a new one.
    bool update_texture(uint32_t id, const TextureData& data) override {
        const auto found = made_.find(id);
        if (found == made_.end() || found->second.kind != Kind::Texture || !data.has_complete_data() ||
            !takes(data))
            return false;
        cur_->cmds.push_back({Op::UpdateTexture, id, 0, 0, 0, cur_->textures.size()});
        cur_->textures.push_back(data);
        texels_queued(data.texels().size());
        return true;
    }
    void destroy_texture(uint32_t id) override {
        if (made_.erase(id)) cur_->cmds.push_back({Op::DestroyTexture, id});
    }

    // The arena's allocations are the renderer's own, under its lock
    // (Renderer::arena_alloc); a free goes in order with the draws, as the
    // renderer frees after what was recorded before it.
    bool arena_alloc(uint32_t vertices, uint32_t* first) override { return !lost_ && r_->arena_alloc(vertices, first); }
    float* arena_attribute(uint32_t attribute, uint32_t first) override {
        if (!lost_) {
            const Catching with(Catches::Loss);
            try {
                return r_->arena_attribute(attribute, first);
            } catch (const DeviceLost& l) {
                lose(l);
            }
        }
        // Given room before the loss, and written for nothing.
        if (nowhere_.empty()) nowhere_.resize(kMostInArena * 4);
        return nowhere_.data();
    }
    void arena_free(uint32_t first, uint32_t vertices) override { cur_->cmds.push_back({Op::ArenaFree, first, vertices}); }

    void draw(const DrawCmd& c) override {
        Batch& b = *cur_;
        DrawRec& rec = b.draws.emplace_back(c);
        // What the renderer may read again at any later draw (a new
        // pipeline's), kept here by key for good: the caller's may not last.
        rec.cmd.vs_code = codes_[0].keep(c.vs_key, c.vs_code);
        rec.cmd.fs_code = codes_[1].keep(c.fs_key, c.fs_code);
        rec.cmd.vs_program = programs_.keep(c.vs_key, c.vs_program);
        rec.cmd.fs_setup = setups_.keep(c.fs_key, c.fs_setup);
        for (uint32_t bits = c.inputs & 0xFFFFu; bits; bits &= bits - 1) {
            const uint32_t n = uint32_t(std::countr_zero(bits));
            if (!c.attributes[n]) continue;
            const bool constant = c.constant_inputs >> n & 1;
            if (!constant && c.arena[n] != DrawCmd::kNoArena) continue;
            rec.attributes[n] = b.bytes.put(c.attributes[n], constant ? 16 : size_t(c.vertex_count) * 16);
            rec.copied |= 1u << n;
        }
        if (c.indices) rec.indices = b.bytes.put(c.indices, size_t(c.index_count) * 4);
        else if (c.indices_u16) rec.indices_u16 = b.bytes.put(c.indices_u16, size_t(c.index_count) * 2);
        if (c.vs_uniforms) {
            // Only the vec4s the program reads (a few dozen of the 194): the
            // renderer looks at no others (put_vertex_uniforms).
            Read& read = read_[(c.vs_key ^ c.vs_key >> 29 ^ c.vs_key >> 47) & 63];
            if (!read.valid || read.key != c.vs_key) read.set(c.vs_key, vs_uniforms_read(rec.cmd.vs_program));
            const auto copy = [&](const float* uniforms, std::byte* to) {
                const auto* from = reinterpret_cast<const std::byte*>(uniforms);
                for (uint32_t k = 0; k < read.runs; ++k) {
                    const size_t at = size_t(read.run[k].first) * 16, end = at + size_t(read.run[k].count) * 16;
                    // (Most are a matrix or less: without a call for each.)
                    if (end - at > 8 * 16) {
                        std::memcpy(to + at, from + at, end - at);
                        continue;
                    }
                    for (size_t vec = at; vec < end; vec += 16) std::memcpy(to + vec, from + vec, 16);
                }
            };
            constexpr size_t kVsBytes = size_t(nv2a::kVsUniformVec4s) * 16;
            // The copy before's when the vec4s it reads are the same there
            // (three draws in four of the Grand Hallway's, with a character's
            // 2 KB of matrices): by their number, else by comparing them.
            const auto all_in = [&](const std::array<uint64_t, 4>& held) {
                return !(read.mask[0] & ~held[0]) && !(read.mask[1] & ~held[1]) && !(read.mask[2] & ~held[2]) && !(read.mask[3] & ~held[3]);
            };
            const auto compare = [&] {
                const std::byte* last = b.bytes.at(b.last_vs);
                const auto* now = reinterpret_cast<const std::byte*>(c.vs_uniforms);
                for (uint32_t k = 0; k < read.runs; ++k)
                    if (std::memcmp(last + size_t(read.run[k].first) * 16, now + size_t(read.run[k].first) * 16, size_t(read.run[k].count) * 16) != 0) return false;
                return true;
            };
            const uint64_t id = c.vs_uniforms_id;
            const bool there = b.last_vs != kNone && all_in(b.last_vs_held);
            const bool named = there && id && (id == b.last_vs_id || (id == b.same_vs_id && all_in(b.same_vs_held)));
            if (named && check_uniforms() && !compare()) stop_run("QILIN_CHECK_UNIFORMS: a draw's vertex uniforms have the number of others");
            if (named) {
                rec.vs_uniforms = b.last_vs, rec.cmd.vs_uniforms_id = b.last_vs_id;
            } else if (there && compare()) {
                rec.vs_uniforms = b.last_vs, rec.cmd.vs_uniforms_id = b.last_vs_id;
                b.same_vs_id = id, b.same_vs_held = read.mask;
            } else {
                copy(c.vs_uniforms, b.bytes.take(kVsBytes, &rec.vs_uniforms));
                b.last_vs = rec.vs_uniforms, b.last_vs_id = id, b.last_vs_held = read.mask, b.same_vs_id = 0;
            }
            if (c.vs_uniforms_before) copy(c.vs_uniforms_before, b.bytes.take(kVsBytes, &rec.vs_uniforms_before));
        }
        if (c.fs_uniforms) {
            // The draw before's when the same (most are: their state is the
            // same, issue_draw's translation kept): read, never written, by
            // the render thread.
            constexpr size_t kFsBytes = size_t(nv2a::kFsUniformVec4s) * 16;
            const uint64_t id = c.fs_uniforms_id;
            const auto compare = [&] { return std::memcmp(b.bytes.at(b.last_fs), c.fs_uniforms, kFsBytes) == 0; };
            const bool named = b.last_fs != kNone && id && (id == b.last_fs_id || id == b.same_fs_id);
            if (named && check_uniforms() && !compare()) stop_run("QILIN_CHECK_UNIFORMS: a draw's pixel uniforms have the number of others");
            if (named || (b.last_fs != kNone && compare())) {
                rec.fs_uniforms = b.last_fs, rec.cmd.fs_uniforms_id = b.last_fs_id;
                if (!named) b.same_fs_id = id;
            } else {
                rec.fs_uniforms = b.last_fs = b.bytes.put(c.fs_uniforms, kFsBytes);
                b.last_fs_id = id, b.same_fs_id = 0;
            }
        }
        b.cmds.push_back({Op::Draw, 0, 0, 0, 0, b.draws.size() - 1});
        if (++b.draw_count >= (waiting_.load(std::memory_order_relaxed) ? kWakingDraws : kBatchDraws)) submit();
    }

    bool extends() const override { return true; }
    bool extend(uint32_t vertices, uint32_t indices, Room& room) override {
        Batch& b = *cur_;
        if (b.cmds.empty() || b.cmds.back().op != Op::Draw) return false;
        DrawRec& rec = b.draws[b.cmds.back().at];
        DrawCmd& c = rec.cmd;
        const uint32_t own = c.inputs & ~c.constant_inputs & 0xFFFFu;
        if (rec.indices == kNone || c.primitive != Primitive::Triangles || !own || (rec.copied & own) != own) return false;
        const uint32_t to_vertices = c.vertex_count + vertices, to_indices = c.index_count + indices;
        if (to_vertices > kMostExtended) return false;
        if (to_vertices > rec.vertex_room || to_indices > rec.index_room) {
            // Copied to where there is room for twice as many.
            const uint32_t vertex_room = std::max(256u, 2 * to_vertices), index_room = std::max(512u, 2 * to_indices);
            const size_t plane = size_t(vertex_room) * 16;
            size_t at = 0;
            b.bytes.take(size_t(std::popcount(own)) * plane + size_t(index_room) * 4, &at);
            for (uint32_t bits = own; bits; bits &= bits - 1, at += plane) {
                size_t& from = rec.attributes[std::countr_zero(bits)];
                std::memcpy(b.bytes.at(at), b.bytes.at(from), size_t(c.vertex_count) * 16);
                from = at;
            }
            std::memcpy(b.bytes.at(at), b.bytes.at(rec.indices), size_t(c.index_count) * 4);
            rec.indices = at, rec.vertex_room = vertex_room, rec.index_room = index_room;
        }
        for (uint32_t bits = own; bits; bits &= bits - 1) {
            const uint32_t n = uint32_t(std::countr_zero(bits));
            room.attributes[n] = reinterpret_cast<float*>(b.bytes.at(rec.attributes[n])) + size_t(c.vertex_count) * 4;
        }
        room.indices = reinterpret_cast<uint32_t*>(b.bytes.at(rec.indices)) + c.index_count;
        room.first = c.vertex_count;
        c.vertex_count = to_vertices, c.index_count = to_indices;
        return true;
    }

    void make_ahead(std::vector<PipelineRecipe> recipes) override {  // (its own lock)
        std::lock_guard<std::mutex> hold(renewing_);
        if (!lost_) r_->make_ahead(std::move(recipes));
    }
    AheadCount ahead_count() override { return lost_ ? AheadCount{} : r_->ahead_count(); }
    void prepare(const DrawCmd& c) override {
        DrawRec& rec = cur_->draws.emplace_back(c);
        rec.cmd.vs_code = codes_[0].keep(c.vs_key, c.vs_code);
        rec.cmd.fs_code = codes_[1].keep(c.fs_key, c.fs_code);
        rec.cmd.vs_program = programs_.keep(c.vs_key, c.vs_program);
        rec.cmd.fs_setup = setups_.keep(c.fs_key, c.fs_setup);
        cur_->cmds.push_back({Op::Prepare, 0, 0, 0, 0, cur_->draws.size() - 1});
    }

    uint32_t create_render_target(uint32_t width, uint32_t height, uint32_t scale) override {
        const uint32_t id = next_id_++;
        made_[id] = {Kind::RenderTarget, width, height, scale};
        cur_->cmds.push_back({Op::CreateRenderTarget, id, width, height, scale});
        return id;
    }
    void set_target_scale(uint32_t id, uint32_t scale) override {
        cur_->cmds.push_back({Op::SetTargetScale, id, scale});
        if (const auto it = made_.find(id); it != made_.end()) it->second.scale = scale;
    }
    uint32_t create_depth_target(uint32_t width, uint32_t height) override {
        const uint32_t id = next_id_++;
        made_[id] = {Kind::DepthTarget, width, height};
        cur_->cmds.push_back({Op::CreateDepthTarget, id, width, height});
        return id;
    }
    void set_render_target(uint32_t id, uint32_t depth) override { cur_->cmds.push_back({Op::SetRenderTarget, id, depth}); }
    // The renderer's answer, known here: whether it samples depth, and the two targets' kinds and sizes.
    bool pack_depth(uint32_t depth_target, uint32_t render_target) override {
        const auto dt = made_.find(depth_target), rt = made_.find(render_target);
        if (!packs_depth_ || dt == made_.end() || rt == made_.end() || dt->second.kind != Kind::DepthTarget ||
            rt->second.kind != Kind::RenderTarget || dt->second.width < rt->second.width || dt->second.height < rt->second.height)
            return false;
        cur_->cmds.push_back({Op::PackDepth, depth_target, render_target});
        return true;
    }
    bool packs_depth() const override { return packs_depth_; }
    Image read_render_target(uint32_t id) override {
        Image im = answer("read_render_target", [&] { return r_->read_render_target(real(id)); });
        const auto it = made_.find(id);
        return im.rgba.empty() && lost_ && it != made_.end() ? black(it->second.width, it->second.height) : im;
    }
    void write_render_target(uint32_t id, const Image& image) override {
        cur_->cmds.push_back({Op::WriteRenderTarget, id, 0, 0, 0, cur_->images.size()});
        cur_->images.push_back(image);
        texels_queued(image.rgba.size());
    }
    void copy_frame_to_target(uint32_t frame_index, uint32_t target_id, const std::vector<CopyRegion>& regions) override {
        cur_->cmds.push_back({Op::CopyFrameToTarget, frame_index, target_id, 0, 0, cur_->regions.size()});
        cur_->regions.push_back(regions);
    }

    Counts counts() const override {
        return const_cast<ThreadedRenderer*>(this)->answer("counts", [&] { return r_->counts(); });
    }
    uint32_t validation_errors() const override {
        return const_cast<ThreadedRenderer*>(this)->answer("validation_errors", [&] { return r_->validation_errors(); });
    }
    void watch_recorded(bool on) override {
        watched_ = on;
        direct("watch_recorded", [&] { r_->watch_recorded(on); });
    }
    std::vector<RecordedDraw> take_recorded() override {
        return answer("take_recorded", [&] { return r_->take_recorded(); });
    }
    // What the render thread has taken from the renderer after each batch (a batch late at most).
    Costs take_costs() override {
        std::lock_guard<std::mutex> hold(m_);
        return std::exchange(costs_, Costs{});
    }
    void set_resolution_scale(uint32_t x, uint32_t y) override {
        direct("set_resolution_scale", [&] { r_->set_resolution_scale(x, y); });
        if (!lost_) return resync();
        config_.scale_x = std::clamp(x, 1u, 8u), config_.scale_y = std::clamp(y, 1u, 8u);  // the next one's
        scale_x_ = config_.scale_x, scale_y_ = config_.scale_y;
    }
    uint32_t resolution_scale_x() const override { return scale_x_; }
    uint32_t resolution_scale_y() const override { return scale_y_; }

    bool lost() const override { return lost_; }
    std::string lost_why() const override {
        std::lock_guard<std::mutex> hold(m_);
        return lost_why_;
    }
    bool renew(bool any_card, std::string* error) override {
        wait_idle("renew");  // (what was queued since is passed over)
        if (!lost_) return true;
        std::lock_guard<std::mutex> hold(renewing_);
        r_.reset();  // first: a window has one surface at a time
        g_refused = 0, g_short = 0, g_short_bytes = 0, g_left_out = 0;  // (what a dying device refused isn't the player's to hear)
        Config want = config_;
        want.only_card = any_card ? std::string() : device_name_;
        want.no_software = any_card;
        if (any_card) want.gpu = -1;
        const Catching with(Catches::AnyFailure);
        try {
            std::unique_ptr<Renderer> made = Renderer::create(want, error);
            if (!made) return false;
            for (uint32_t k = 0; k < buffers_ && made->back_index() != back_; ++k) made->present_unseen();
            made->set_picture(picture_);
            made->set_anisotropy(anisotropy_);
            if (gamma_set_) made->set_gamma_ramp(gamma_);
            made->narrow(narrow_[0], narrow_[1], narrow_[2]);
            if (watched_) made->watch_recorded(true);
            std::ranges::fill(real_, 0);
            for (const auto& [id, m] : made_) {
                if (m.kind == Kind::RenderTarget) set_real(id, made->create_render_target(m.width, m.height, m.scale));
                else if (m.kind == Kind::DepthTarget) set_real(id, made->create_depth_target(m.width, m.height));
            }
            r_ = std::move(made);
        } catch (const DeviceLost& l) {
            if (error) *error = l.text;
            return false;
        }
        nowhere_ = {};
        mirror_card();
        lost_ = false;
        resync();
        return true;
    }

private:
    enum class Kind : uint8_t { Texture, RenderTarget, DepthTarget };
    struct Made {
        Kind kind;
        uint32_t width, height;
        uint32_t scale = 0;  // a render target's own
    };

    // ---- the game's thread
    // The copy kept of what `from` points to, by key: the first one seen
    // (a key names its code, as the renderer's own caches have it).
    template <class T>
    struct Kept {
        std::unordered_map<uint64_t, T> by_key;
        struct Entry {
            uint64_t key = 0;
            const T* kept = nullptr;
        };
        std::array<Entry, 64> recent;  // the keys asked for last: a draw's is nearly always one
        const T* keep(uint64_t key, const T* from) {
            if (!from) return nullptr;
            Entry& e = recent[(key ^ key >> 29 ^ key >> 47) & 63];
            if (e.kept && e.key == key) return e.kept;
            auto [it, fresh] = by_key.try_emplace(key);
            if (fresh) it->second = *from;
            e = {key, &it->second};
            return e.kept;  // (a node: it stays where it is as the map grows, read by the render thread)
        }
    };
    // The vertex uniforms programs read (vs_uniforms_read), by their keys:
    // the last few (the game switches between a handful of programs from
    // draw to draw).
    // As the runs of vec4s next to one another.
    struct Read {
        struct Run {
            uint8_t first, count;
        };
        bool valid = false;
        uint64_t key = 0;
        uint32_t runs = 0;
        std::array<Run, (nv2a::kVsUniformVec4s + 1) / 2> run;
        std::array<uint64_t, 4> mask{};  // the same, a bit each
        void set(uint64_t k, const std::array<uint64_t, 4>& bits) {
            valid = true, key = k, runs = 0, mask = bits;
            for (uint32_t n = 0; n < nv2a::kVsUniformVec4s; ++n) {
                if (!(bits[n / 64] >> (n % 64) & 1)) continue;
                if (runs && uint32_t(run[runs - 1].first) + run[runs - 1].count == n) ++run[runs - 1].count;
                else run[runs++] = {uint8_t(n), 1};
            }
        }
    };
    std::array<Read, 64> read_{};
    void texels_queued(size_t bytes) {
        if ((cur_->texels += bytes) >= kBatchTexels) submit();
    }
    void submit() {
        if (cur_->cmds.empty()) return;
        const size_t texels = cur_->texels;
        std::unique_ptr<Batch> next;
        {
            std::unique_lock<std::mutex> hold(m_);
            wait_answering(to_producer_, hold, [&] { return queue_.size() < kMostQueued && (!texels_waiting_ || texels_waiting_ + texels <= kMostTexels); });
            texels_waiting_ += texels;
            queue_.push_back(std::move(cur_));
            next = spare_.take();
        }
        to_worker_.notify_one();
        cur_ = next ? std::move(next) : std::make_unique<Batch>();
    }
    // A present (or a showing of the front buffer) queued: the batch goes, and
    // this thread waits until the present before it is done.
    void queue_present() {
        ++cur_->presents;
        submit();
        ++presents_queued_;
        std::unique_lock<std::mutex> hold(m_);
        // One present ahead of the render thread, or two with
        // QILIN_FRAMES_AHEAD=2 (more lag, for measuring).
        static const uint64_t ahead = [] { const char* e = std::getenv("QILIN_FRAMES_AHEAD"); return e && *e == '2' ? 2ull : 1ull; }();
        wait_answering(to_producer_, hold, [&] { return presents_queued_ - presents_done_ <= ahead; });
        if (keeps_short()) to_producer_.wait_for(hold, kOwnPresentWait, [&] { return presents_queued_ == presents_done_; });
        if (stats_ && presents_queued_ % 600 == 0) print_stats_locked();
    }
    // Everything queued done, and the render thread waiting for more: the
    // renderer is this thread's until the next call that queues.
    void wait_idle(const char* why) {
        submit();
        std::unique_lock<std::mutex> hold(m_);
        wait_answering(to_producer_, hold, [&] { return queue_.empty() && !busy_; });
        ++waits_[why];
    }
    // On a lost device the answer is an empty one.
    template <class F>
    auto answer(const char* why, F&& f) -> decltype(f()) {  // (declared, not deduced: used above its body)
        wait_idle(why);
        if (lost_) return {};
        const Catching with(Catches::Loss);
        try {
            return f();
        } catch (const DeviceLost& l) {
            lose(l);
        }
        return {};
    }
    template <class F>
    void direct(const char* why, F&& f) {
        (void)answer(why, [&] { return f(), true; });
    }
    static Image black(uint32_t width, uint32_t height) { return {width, height, std::vector<uint8_t>(size_t(width) * height * 4)}; }
    // A frame read back; from a lost device a black one of the game's size (its callers count on that).
    Image sized(Image&& im) const { return im.rgba.empty() && lost_ ? black(config_.width, config_.height) : std::move(im); }
    // What this side mirrors, as the renderer has it (on this thread, the
    // render thread idle). The frame buffers' numbers and the count of frames
    // are this side's own from the start on: a renderer made anew begins its own.
    void resync() {
        scale_x_ = r_->resolution_scale_x(), scale_y_ = r_->resolution_scale_y();
        picture_ = r_->picture();
    }
    void mirror_card() {
        device_name_ = r_->device_name(), cards_ = r_->cards();
        takes_blocks_ = r_->takes_blocks(), takes_bc7_ = r_->takes_bc7(), wide_lines_ = r_->wide_lines(), packs_depth_ = r_->packs_depth();
        max_anisotropy_ = r_->max_anisotropy();
    }
    // The device is gone: the renderer is called no more. (On the thread that met it: the
    // render thread, or the game's with that one idle or, for the arena, at work.)
    void lose(const DeviceLost& l) {
        std::lock_guard<std::mutex> hold(m_);
        if (lost_) return;
        config_ = r_->config();
        lost_why_ = l.text;
        lost_ = true;  // (last: config() reads the copy from here on)
    }
    void print_stats() {
        std::lock_guard<std::mutex> hold(m_);
        print_stats_locked();
    }
    void print_stats_locked() {
        std::string why;
        for (const auto& [name, n] : waits_) why += " " + std::string(name) + " " + std::to_string(n);
        std::fprintf(stderr, "qilin: render thread: %llu presents, the game's thread waited for it to be idle %s\n",
                     (unsigned long long)presents_queued_, why.empty() ? "never" : ("for" + why).c_str());
    }

    // ---- the render thread
    void work() {
#if defined(_WIN32)
        // Above the game's thread: it mostly waits for the GPU, and when the
        // GPU is done its next frame shouldn't wait behind a busy machine's
        // other programs (as a yielding thread waited seconds: precise_wait.cpp).
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#else
        host::raise_this_thread(host::ThreadRole::game);  // (a picture waits for it as for the game's own)
#endif
        std::vector<std::unique_ptr<Batch>> gone;
        const Catching with(Catches::Loss);
        for (;;) {
            std::unique_ptr<Batch> b;
            {
                std::unique_lock<std::mutex> hold(m_);
                if (queue_.empty()) waiting_.store(true, std::memory_order_relaxed);
                to_worker_.wait(hold, [&] { return !queue_.empty() || stop_; });
                waiting_.store(false, std::memory_order_relaxed);
                if (queue_.empty()) {  // stopping, and nothing left
                    ended_ = true;
                    to_producer_.notify_all();
                    return;
                }
                b = std::move(queue_.front());
                queue_.pop_front();
                busy_ = true;
            }
            Costs k;
            if (!lost_) {
                try {
                    run(*b);
                    scale_x_ = r_->resolution_scale_x(), scale_y_ = r_->resolution_scale_y();
                    k = r_->take_costs();
                } catch (const DeviceLost& l) {
                    lose(l);
                }
            }  // (else passed over: renew has what counts of it from the game's side)
            // Emptied before the lock is taken: its textures' megabytes are
            // freed here, and the game's thread wants the lock at each batch.
            const uint32_t presents = b->presents;
            const size_t texels = b->texels;
            b->clear();
            {
                std::lock_guard<std::mutex> hold(m_);
                costs_.pipelines += k.pipelines, costs_.textures += k.textures;
                costs_.pipeline_ms += k.pipeline_ms, costs_.texture_ms += k.texture_ms;
                costs_.gpu_wait_ms += k.gpu_wait_ms, costs_.display_wait_ms += k.display_wait_ms;
                presents_done_ += presents;
                texels_waiting_ -= texels;
                busy_ = false;
                spare_.give(std::move(b), gone);
            }
            to_producer_.notify_all();
            gone.clear();
        }
    }
    uint32_t real(uint32_t id) const {
        if (id == 0 || id == kDeviceDepth) return id;
        return id < real_.size() ? real_[id] : 0;
    }
    void set_real(uint32_t id, uint32_t to) {
        if (id >= real_.size()) real_.resize(std::max<size_t>(id + 1, real_.size() * 2), 0);
        real_[id] = to;
    }
    void run(Batch& b) {
        for (const Cmd& k : b.cmds) {
            switch (k.op) {
            case Op::Clear: {
                ClearArgs args;
                std::memcpy(&args, b.bytes.at(k.at), sizeof args);
                const Rect* rects = k.at2 == kNone ? nullptr : reinterpret_cast<const Rect*>(b.bytes.at(k.at2));
                r_->clear(rects, k.a, k.b, args.rgba, args.depth, k.c);
                break;
            }
            case Op::Present: r_->present(); break;
            case Op::PresentUnseen: r_->present_unseen(); break;
            case Op::PresentAgain: r_->present_again(); break;
            case Op::ShowFront: r_->show_front(); break;
            case Op::SetPicture: {
                Picture p;
                std::memcpy(static_cast<void*>(&p), b.bytes.at(k.at), sizeof p);
                r_->set_picture(p);
                break;
            }
            case Op::SetAnisotropy: r_->set_anisotropy(k.a); break;
            case Op::TryRefused: r_->try_refused(k.a); break;
            case Op::EndScene: {
                SceneEnd s;
                std::memcpy(static_cast<void*>(&s), b.bytes.at(k.at), sizeof s);
                r_->end_scene(s);
                break;
            }
            case Op::SceneEffects: {
                Renderer::SceneEffects e;
                std::memcpy(static_cast<void*>(&e), b.bytes.at(k.at), sizeof e);
                r_->scene_effects(e);
                break;
            }
            case Op::Narrow: {
                float values[3];
                std::memcpy(values, b.bytes.at(k.at), sizeof values);
                r_->narrow(values[0], values[1], values[2]);
                break;
            }
            case Op::SetOverlay: r_->set_overlay(std::move(b.overlays[k.at])); break;
            case Op::WriteFrameBuffer: r_->write_frame_buffer(k.a, b.images[k.at]); break;
            case Op::WriteFrameBufferRect: r_->write_frame_buffer_rect(k.a, k.b, k.c, b.images[k.at]); break;
            case Op::SetGammaRamp: {
                uint8_t ramp[3][256];
                std::memcpy(ramp, b.bytes.at(k.at), sizeof ramp);
                r_->set_gamma_ramp(ramp);
                break;
            }
            case Op::CreateTexture: set_real(k.a, r_->create_texture(b.textures[k.at])); break;
            case Op::UpdateTexture:
                if (const uint32_t id = real(k.a); !id || !r_->update_texture(id, b.textures[k.at])) {
                    if (id) r_->destroy_texture(id);
                    set_real(k.a, r_->create_texture(b.textures[k.at]));
                }
                break;
            case Op::DestroyTexture:
                if (const uint32_t id = real(k.a)) r_->destroy_texture(id), set_real(k.a, 0);
                break;
            case Op::ArenaFree: r_->arena_free(k.a, k.b); break;
            case Op::Draw: {
                DrawRec& rec = b.draws[k.at];
                DrawCmd& c = rec.cmd;
                for (uint32_t bits = rec.copied; bits; bits &= bits - 1) {
                    const uint32_t n = uint32_t(std::countr_zero(bits));
                    c.attributes[n] = reinterpret_cast<const float*>(b.bytes.at(rec.attributes[n]));
                }
                if (rec.indices != kNone) c.indices = reinterpret_cast<const uint32_t*>(b.bytes.at(rec.indices));
                if (rec.indices_u16 != kNone) c.indices_u16 = b.bytes.at(rec.indices_u16);
                if (rec.vs_uniforms != kNone) c.vs_uniforms = reinterpret_cast<const float*>(b.bytes.at(rec.vs_uniforms));
                if (rec.vs_uniforms_before != kNone) c.vs_uniforms_before = reinterpret_cast<const float*>(b.bytes.at(rec.vs_uniforms_before));
                if (rec.fs_uniforms != kNone) c.fs_uniforms = reinterpret_cast<const float*>(b.bytes.at(rec.fs_uniforms));
                for (uint32_t& t : c.textures) t = real(t);
                r_->draw(c);
                break;
            }
            case Op::Prepare: r_->prepare(b.draws[k.at].cmd); break;
            case Op::CreateRenderTarget: set_real(k.a, r_->create_render_target(k.b, k.c, k.d)); break;
            case Op::CreateDepthTarget: set_real(k.a, r_->create_depth_target(k.b, k.c)); break;
            case Op::SetRenderTarget: r_->set_render_target(real(k.a), real(k.b)); break;
            case Op::SetTargetScale: r_->set_target_scale(real(k.a), k.b); break;
            case Op::PackDepth: r_->pack_depth(real(k.a), real(k.b)); break;
            case Op::WriteRenderTarget: r_->write_render_target(real(k.a), b.images[k.at]); break;
            case Op::CopyFrameToTarget: r_->copy_frame_to_target(k.a, real(k.b), b.regions[k.at]); break;
            }
        }
    }

    std::unique_ptr<Renderer> r_;
    // The game's thread's: what it mirrors, and its batch.
    std::string device_name_;
    std::vector<std::string> cards_;
    bool takes(const TextureData& t) const {
        return t.blocks == Blocks::None || ((t.blocks == Blocks::Bc7 ? takes_bc7_ : takes_blocks_) && t.depth == 1);
    }
    bool takes_bc7_ = false;
    bool takes_blocks_ = false, wide_lines_ = false, packs_depth_ = false, stats_ = false;
    uint32_t max_anisotropy_ = 1, buffers_ = 2, back_ = 0, front_ = 0;
    std::atomic<uint32_t> scale_x_{1}, scale_y_{1};  // (the render thread lowers them where memory runs out: Renderer's create_render_target)
    uint64_t frames_ = 0, presents_queued_ = 0;
    Picture picture_;
    // And what a renderer made anew is told again (renew).
    uint32_t anisotropy_ = 1;
    uint8_t gamma_[3][256] = {};
    bool gamma_set_ = false, watched_ = false;
    std::array<float, 3> narrow_{0, 1, 1};
    std::vector<float> nowhere_;  // arena_attribute's on a lost device
    uint32_t next_id_ = 1;
    std::unordered_map<uint32_t, Made> made_;  // live textures and targets by producer-side id
    Kept<std::vector<uint32_t>> codes_[2];  // vertex, fragment: by key
    Kept<vsh::Program> programs_;
    Kept<nv2a::CombinerSetup> setups_;
    std::unique_ptr<Batch> cur_;
    std::unordered_map<std::string, uint64_t> waits_;  // why the game's thread waited for the render thread to be idle
    // The render thread's: what each id became.
    std::vector<uint32_t> real_;
    // The device is lost: r_ isn't called, and is null between two tries of renew.
    std::atomic<bool> lost_{false};
    Config config_;             // the lost one's, from then on
    mutable std::mutex renewing_;  // held while r_ is replaced, and by what calls it from any thread
    // Between them, under m_.
    std::string lost_why_;
    mutable std::mutex m_;
    std::condition_variable to_worker_, to_producer_;
    std::deque<std::unique_ptr<Batch>> queue_;
    SpareBatches<Batch> spare_{kMostSpare};
    std::atomic<bool> waiting_{false};  // the render thread, for a batch (read without m_: a hint)
    uint64_t presents_done_ = 0;
    size_t texels_waiting_ = 0;  // bytes of texels in the batches queued and the one being done
    bool busy_ = false, stop_ = false, ended_ = false;
    Costs costs_;
    std::thread worker_;
};

}  // namespace

std::array<uint64_t, 4> vs_uniforms_read(const vsh::Program* program) {
    std::array<uint64_t, 4> read{};
    bool all = !program;
    if (program)
        for (const vsh::Instruction& in : program->code) {
            const bool reads = (in.uses_a() && in.a.kind == vsh::Src::Const) ||
                               (in.uses_b() && in.b.kind == vsh::Src::Const) ||
                               (in.uses_c() && in.c.kind == vsh::Src::Const);
            if (reads) {
                if (in.relative || in.constant >= nv2a::kVsConstants) all = true;
                else read[in.constant / 64] |= uint64_t(1) << (in.constant % 64);
            }
            if (in.final || all) break;
        }
    if (all) read = {~0ull, ~0ull, ~0ull, ~0ull};
    for (const uint32_t own : {nv2a::kVsScreen, nv2a::kVsPixels}) read[own / 64] |= uint64_t(1) << (own % 64);
    return read;
}

void* render_thread_handle() { return g_render_thread.load(); }

std::unique_ptr<Renderer> make_threaded(std::unique_ptr<Renderer> inner) {
    if (!inner) return inner;
    auto threaded = std::make_unique<ThreadedRenderer>(std::move(inner));
    if (threaded->start(inner)) return threaded;
    std::fprintf(stderr, "qilin: no thread to be had for the drawing: the game's own does it\n");
    return inner;
}

}  // namespace qilin::gfx
