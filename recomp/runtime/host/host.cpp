#include "host.hpp"
#include "build_line.hpp"
#include "clock.hpp"
#include "fatal.hpp"
#include "japan_layout.hpp"
#include "strf.hpp"
#include "trouble.hpp"

#include <atomic>
#include <bit>
#include <chrono>
#include <initializer_list>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <string_view>
#include <vector>
#include <span>

namespace qilin::host {
namespace {

constexpr KernelExport kExports[] = {
#include "kernel_exports.inc"
};

struct Hle {
    const char* name;
    HleFn fn;
};
std::map<uint32_t, Hle>& registry() {
    static std::map<uint32_t, Hle> r;
    return r;
}
std::vector<Region>& regions() {
    static std::vector<Region> r;
    return r;
}
thread_local rt::Context* g_current = nullptr;

}  // namespace

const KernelExport* kernel_export(uint32_t ordinal) {
    const auto it = std::ranges::lower_bound(kExports, ordinal, {}, &KernelExport::ordinal);
    return it != std::end(kExports) && it->ordinal == ordinal ? &*it : nullptr;
}

void register_hle(uint32_t guest_addr, const char* name, HleFn fn) { registry()[guest_addr] = {name, fn}; }

namespace {
struct MmioReg {
    const char* name;
    MmioRead read;
};
std::map<uint32_t, MmioReg>& mmio() {
    static std::map<uint32_t, MmioReg> r;
    return r;
}
}  // namespace
void register_mmio_read(uint32_t addr, const char* name, MmioRead fn) { mmio()[addr] = {name, fn}; }
size_t hle_count() { return registry().size(); }

uint32_t arg(const rt::Context& c, int i) {
    const rt::Mem m{c.mem, c.mem_size};
    return rt::ld32(m, c.esp + 4u + 4u * uint32_t(i), 0);
}

void ret(rt::Context& c, uint32_t eax, uint32_t arg_bytes) {
    const rt::Mem m{c.mem, c.mem_size};
    c.ret_to = rt::ld32(m, c.esp, 0);
    c.esp += 4u + arg_bytes;
    c.eax = eax;
}

// Physical addresses are 28 bits on the Xbox (D3D masks resource addresses to
// them), so contiguous memory stays below 256 MB whatever the RAM size.
uint32_t contiguous(uint32_t bytes, uint32_t lowest, uint32_t highest, uint32_t align, uint32_t protect, bool report_failure) {
    VirtualMemory& v = vm();
    const uint32_t a = std::max<uint32_t>(align, VirtualMemory::kPage);
    uint32_t at = physical_room((uint64_t(bytes) + VirtualMemory::kPage - 1) & ~uint64_t(VirtualMemory::kPage - 1))
                      ? v.reserve(0, bytes, protect, true, a & (a - 1) ? VirtualMemory::kPage : a, lowest & 0x0FFFFFFFu,
                                  std::min<uint32_t>(highest, kPhysicalLimit - 1))
                      : 0;
    if (at) v.commit(at, v.region_size(at), protect);
    else if (report_failure && bytes) out_of_memory("contiguous memory", bytes);  // (0 bytes gets 0, as from the kernel: not a lack of memory)
    return at;
}

// The title gets 0 or STATUS_NO_MEMORY, as from the Xbox's own kernel, and
// many titles don't check (they don't run out on the hardware): said on the
// console, with what's in use, since what follows may be a fault elsewhere.
void out_of_memory(const char* what, uint32_t bytes) {
    const VirtualMemory& v = vm();
    std::printf("qilin_run: %s: no room for %u bytes (%llu KB of contiguous memory, %llu KB of virtual memory committed, of %u KB)\n", what, bytes,
                static_cast<unsigned long long>(v.reserved_bytes() / 1024),
                static_cast<unsigned long long>(virtual_memory().committed_bytes() / 1024), (v.hi() - v.lo()) / 1024);
    std::fflush(stdout);
}

bool physical_room(uint64_t bytes) {
    const VirtualMemory& v = vm();
    return v.reserved_bytes() + virtual_memory().committed_bytes() + bytes <= uint64_t(v.hi() - v.lo());
}

void VirtualMemory::init(uint8_t* ram, uint32_t lo, uint32_t hi, bool host_backed) {
    ram_ = ram;
    lo_ = lo;
    hi_ = hi;
    host_backed_ = host_backed;
    committed_ = reserved_ = 0;
    regions_.clear();
    searched_ = {};
}

uint32_t VirtualMemory::reserve(uint32_t base, uint32_t size, uint32_t protect, bool top_down, uint32_t align, uint32_t lowest,
                               uint32_t highest) {
    if (!size || hi_ <= lo_ || !align || (align & (align - 1))) return 0;
    const uint64_t first = base ? base & ~(kGranularity - 1) : 0;
    const uint64_t end = (uint64_t(base) + size + kPage - 1) & ~uint64_t(kPage - 1);
    const uint64_t bytes = base ? end - first : end;
    if (bytes > uint64_t(hi_) - lo_) return 0;
    const uint64_t lim_lo = std::max<uint64_t>(lo_, lowest), lim_hi = std::min<uint64_t>(hi_, uint64_t(highest) + 1);
    if (lim_hi <= lim_lo || bytes > lim_hi - lim_lo) return 0;
    auto free_at = [&](uint64_t at) {  // [at, at + bytes) inside the range and clear of every reservation
        if (at < lim_lo || at + bytes > lim_hi) return false;
        auto it = regions_.upper_bound(uint32_t(at));
        if (it != regions_.end() && it->first < at + bytes) return false;
        if (it != regions_.begin()) {
            --it;
            if (uint64_t(it->first) + it->second.size > at) return false;
        }
        return true;
    };
    uint64_t at = 0;
    if (base) {
        at = first;
        if (!free_at(at)) return 0;
    } else {
        // Candidate starts: the range's end and the edges of each reservation,
        // the first that is free. A scene's start asks many times over, among
        // many reservations: next to one, only its neighbour can be in the way
        // (or gives the same candidate itself).
        auto up = [&](uint64_t v) { return (v + align - 1) & ~uint64_t(align - 1); };
        auto down = [&](uint64_t v) { return v & ~uint64_t(align - 1); };
        at = top_down ? down(lim_hi - bytes) : up(lim_lo);
        bool found = free_at(at);
        if (!top_down) {
            for (auto it = regions_.begin(); !found && it != regions_.end();) {
                at = up(uint64_t(it->first) + it->second.size);
                ++it;
                found = at >= lim_lo && at + bytes <= lim_hi && (it == regions_.end() || it->first >= at + bytes);
            }
        } else {
            // From where an earlier search for as much or less ended: a
            // scene's hundreds of resources lie side by side, and each walked
            // past all of those before it.
            uint64_t highest_start = UINT32_MAX;
            for (const Searched& s : searched_)
                if (s.bytes && s.bytes <= bytes && s.align <= align && s.limit >= lim_hi) highest_start = std::min(highest_start, s.start);
            const uint64_t from = std::min<uint64_t>(highest_start + bytes + align - 1, UINT32_MAX);
            for (auto it = std::make_reverse_iterator(regions_.upper_bound(uint32_t(from))); !found && it != regions_.rend();) {
                const uint64_t below = it->first;
                ++it;
                if (below < bytes) break;  // (nor below any lower one)
                at = down(below - bytes);
                found = at >= lim_lo && at + bytes <= lim_hi && (it == regions_.rend() || uint64_t(it->first) + it->second.size <= at);
            }
        }
        if (!found) return 0;
        if (top_down) {
            Searched& s = searched_[std::min<size_t>(size_t(std::bit_width(bytes / kPage)) - 1, searched_.size() - 1)];
            if (!s.bytes || (bytes <= s.bytes && align <= s.align && lim_hi >= s.limit)) s = {bytes, align, lim_hi, at};
        }
    }
    reserved_ += bytes;
    regions_[uint32_t(at)] = Region{uint32_t(bytes), protect, std::vector<uint32_t>(size_t(bytes / kPage), 0)};
    return uint32_t(at);
}

const std::pair<const uint32_t, VirtualMemory::Region>* VirtualMemory::find(uint32_t addr) const {
    auto it = regions_.upper_bound(addr);
    if (it == regions_.begin()) return nullptr;
    --it;
    return addr - it->first < it->second.size ? &*it : nullptr;
}

bool VirtualMemory::commit(uint32_t base, uint32_t size, uint32_t protect) {
    if (!size) return false;
    const uint32_t first = base & ~(kPage - 1);
    const uint64_t end = (uint64_t(base) + size + kPage - 1) & ~uint64_t(kPage - 1);
    const auto* r = find(first);
    if (!r || end > uint64_t(r->first) + r->second.size || end == first) return false;
    auto& pages = const_cast<Region&>(r->second).page_protect;
    if (host_backed_) commit_guest_pages(first, uint32_t(end - first));
    for (uint64_t a = first; a < end; a += kPage) {
        uint32_t& p = pages[size_t((a - r->first) / kPage)];
        if (!p) std::memset(ram_ + a, 0, kPage), committed_ += kPage;
        p = protect ? protect : 4;
    }
    return true;
}

bool VirtualMemory::decommit(uint32_t base, uint32_t size) {
    const uint32_t first = base & ~(kPage - 1);
    const auto* r = find(first);
    if (!r || (!size && base != r->first)) return false;
    const uint64_t end = size ? (uint64_t(base) + size + kPage - 1) & ~uint64_t(kPage - 1) : uint64_t(r->first) + r->second.size;
    if (end > uint64_t(r->first) + r->second.size) return false;
    auto& pages = const_cast<Region&>(r->second).page_protect;
    for (uint64_t a = first; a < end; a += kPage) {
        uint32_t& p = pages[size_t((a - r->first) / kPage)];
        if (p) committed_ -= kPage;
        p = 0;
    }
    if (host_backed_) free_guest_pages(first, uint32_t(end - first));
    return true;
}

bool VirtualMemory::release(uint32_t base) {
    const auto it = regions_.find(base);
    if (it == regions_.end()) return false;
    if (host_backed_) free_guest_pages(base, it->second.size);
    for (const uint32_t p : it->second.page_protect) committed_ -= p ? kPage : 0;
    reserved_ -= it->second.size;
    for (Searched& s : searched_) s.start = std::max<uint64_t>(s.start, uint64_t(base) + it->second.size);
    regions_.erase(it);
    return true;
}

uint64_t VirtualMemory::uncommitted_bytes(uint32_t base, uint32_t size) const {
    const uint32_t first = base & ~(kPage - 1);
    const uint64_t end = (uint64_t(base) + size + kPage - 1) & ~uint64_t(kPage - 1);
    const auto* r = find(first);
    if (!r || end > uint64_t(r->first) + r->second.size) return 0;
    uint64_t n = 0;
    for (uint64_t a = first; a < end; a += kPage) n += r->second.page_protect[size_t((a - r->first) / kPage)] ? 0 : kPage;
    return n;
}

uint32_t VirtualMemory::region_size(uint32_t base) const {
    const auto it = regions_.find(base);
    return it == regions_.end() ? 0 : it->second.size;
}

std::optional<VirtualMemory::Info> VirtualMemory::query(uint32_t addr) const {
    if (addr < lo_ || addr >= hi_) return std::nullopt;
    const uint32_t page = addr & ~(kPage - 1);
    if (const auto* r = find(page)) {
        const auto& pages = r->second.page_protect;
        size_t k = (page - r->first) / kPage;
        const uint32_t p = pages[k];
        size_t e = k;
        while (e < pages.size() && (pages[e] != 0) == (p != 0) && (!p || pages[e] == p)) ++e;
        return Info{page, r->first, r->second.protect, uint32_t((e - k) * kPage), p ? kMemCommit : kMemReserve, p, kMemPrivate};
    }
    // Free: up to the next reservation or the end of the range.
    const auto next = regions_.upper_bound(page);
    const uint32_t end = next == regions_.end() ? hi_ : next->first;
    return Info{page, 0, 0, end - page, kMemFree, 1, 0};  // PAGE_NOACCESS
}

VirtualMemory& vm() {
    static VirtualMemory v;
    return v;
}
VirtualMemory& virtual_memory() {
    static VirtualMemory v;
    return v;
}

namespace {
MemoryMap g_map{kRetailRamMb << 20};
}
const MemoryMap& memory_map() { return g_map; }
void set_memory_map(MemoryMap m) { g_map = m; }

void set_regions(std::vector<Region> r) { regions() = std::move(r); }
void set_current(rt::Context* c) { g_current = c; }
rt::Context* current_context() { return g_current; }

namespace {
// The XDK library symbols XbSymbolDatabase found in this build when it was
// lifted, then those game.hpp identifies by reading them (which the
// database lacks), found by their byte patterns: gen::kXdkSymbols. A deque:
// the tests' tables grow while pointers into them are held.
struct BuildTables {
    std::deque<XdkSymbol> symbols;
    std::deque<std::string> names;  // the tests' made-up symbols' names
    std::vector<BuildAddress> addresses;
    bool test = false;
};
BuildTables& build_tables() {
    static BuildTables t;
    return t;
}
}  // namespace

void set_build_tables(std::vector<XdkSymbol> symbols, std::vector<BuildAddress> addresses, bool japan_layout) {
    BuildTables& t = build_tables();
    t.symbols.assign(symbols.begin(), symbols.end());
    t.addresses = std::move(addresses);
    t.test = false;
    g_japan_layout = japan_layout;
}

bool g_japan_layout = false;
namespace {
uint32_t layout_lookup(uint32_t reference, std::span<const std::pair<uint32_t, uint32_t>> values) {
    const auto it = std::ranges::lower_bound(values, reference, {}, &std::pair<uint32_t, uint32_t>::first);
    if (it == values.end() || it->first != reference)
        rt::trap(reference, "no Japan/Asia runtime layout entry for this reference");
    return it->second;
}
}  // namespace

bool japan_layout() { return g_japan_layout; }
uint32_t japan_layout_address(uint32_t reference) { return layout_lookup(reference, kJapanAddresses); }
uint32_t japan_device_offset(uint32_t reference) { return layout_lookup(reference, kJapanDeviceOffsets); }

void use_test_build_tables() {
    BuildTables& t = build_tables();
    // D3D's variables, which the replacements read and write: where the
    // pinned build has them, inside the tests' guest memory.
    t.symbols = {
        {0x00181970, "D3D8", "D3D_g_DeferredTextureState"}, {0x00181B70, "D3D8", "D3D_g_RenderState"},
        {0x00181D90, "D3D8", "D3D_g_ComplexRenderState"},   {0x00181E08, "D3D8", "D3D_g_pDevice"},
        {0x001842A0, "D3D8", "D3D_g_Stream"},               {0x001FCDC8, "XAPILIB", "g_DeviceType_Gamepad"},
    };
    t.names.clear();
    t.addresses.clear();
    t.test = true;
    g_japan_layout = false;
}

uint32_t build_address(std::string_view name) {
    BuildTables& t = build_tables();
    for (const BuildAddress& a : t.addresses)
        if (a.name == name) return a.address;
    if (t.test) {
        t.addresses.push_back({std::string(name), 0x00F80000u + 16u * uint32_t(t.addresses.size())});
        return t.addresses.back().address;
    }
    static std::string why;
    why = strf("the lift didn't record where this build has %.*s (gen/build.cpp): lift the game again with this qilin",
               int(name.size()), name.data());
    rt::trap(0, why.c_str());
}

const XdkSymbol* xdk_symbol(uint32_t a) {
    for (const XdkSymbol& s : build_tables().symbols)
        if (s.address == a) return &s;
    return nullptr;
}
const XdkSymbol* xdk_symbol(std::string_view name, bool made_up) {
    BuildTables& t = build_tables();
    for (const XdkSymbol& s : t.symbols)
        if (name == s.name) return &s;
    if (t.test && made_up) {
        const std::string& kept = t.names.emplace_back(name);
        t.symbols.push_back({0x00F00000u + 16u * uint32_t(t.names.size() - 1), "TEST", kept.c_str()});
        return &t.symbols.back();
    }
    return nullptr;
}

std::string describe(uint32_t a) {
    if (a >= 0x80000000u && a < 0x80001000u) {
        const KernelExport* e = kernel_export(a & 0xFFFu);
        return e ? strf("kernel %s (ordinal %u)", e->name, unsigned(e->ordinal)) : strf("kernel ordinal %u", a & 0xFFFu);
    }
    if (const XdkSymbol* s = xdk_symbol(a)) return strf("%s %s (%08X)", s->library, s->name, a);
    for (const Region& r : regions())
        if (a >= r.lo && a < r.hi) return strf("%s code at %08X", r.name.c_str(), a);
    return strf("%08X", a);
}

namespace {
std::atomic<uint64_t> g_frames_shown{0};
}
uint64_t frames_shown() { return g_frames_shown.load(std::memory_order_relaxed); }
void frame_shown() {
    if (g_frames_shown.fetch_add(1, std::memory_order_relaxed) + 1 != kStartedFrames) return;
    if (void (*const started)() = g_start_over.load()) started();
}

int xdk_ret_bytes(std::string_view name) {
    struct Pops {
        const char* name;
        int bytes;
    };
    static constexpr Pops kPops[] = {
        {"", -1},
#include "xdk_ret_bytes.inc"
    };
    for (const Pops& p : kPops)
        if (name == p.name) return p.bytes;
    return -1;
}

}  // namespace qilin::host

namespace qilin::rt {

namespace {
// QILIN_TRACE_HLE=1 logs every replacement call: caller, arguments, result.
bool trace_hle() {
    static const bool trace = [] {
        const char* v = std::getenv("QILIN_TRACE_HLE");
        return v && *v && *v != '0';
    }();
    return trace;
}
}  // namespace

void call_unlifted(Context& c, uint32_t target) {
    // The replacement by a small direct-mapped cache before the tree:
    // thousands of calls a frame (the Direct3D state, textures and draws)
    // made the tree's lookup 3.5% of the game's thread. Its nodes stay put.
    struct Cached {
        uint32_t target = 0;
        const host::Hle* hle = nullptr;
    };
    thread_local Cached cache[1024];
    Cached& slot = cache[(target * 0x9E3779B1u) >> 22];
    const host::Hle* hle = slot.target == target ? slot.hle : nullptr;
    if (!hle) {
        const auto& r = host::registry();
        if (const auto it = r.find(target); it != r.end()) hle = &it->second, slot = {target, hle};
    }
    if (hle) {
        host::g_last_call.store(hle->name, std::memory_order_relaxed);
        if (trace_hle()) [[unlikely]] {
            const Mem m{c.mem, c.mem_size};
            std::fprintf(stderr, "hle %08X %s(%08X %08X %08X %08X %08X %08X)", ld32(m, c.esp, 0), hle->name,
                         host::arg(c, 0), host::arg(c, 1), host::arg(c, 2), host::arg(c, 3), host::arg(c, 4), host::arg(c, 5));
            hle->fn(c);
            std::fprintf(stderr, " = %08X\n", c.eax);
            return;
        }
        hle->fn(c);
        return;
    }
    const Mem m{c.mem, c.mem_size};
    const uint32_t caller = c.esp + 4 <= c.mem_size ? ld32(m, c.esp, 0) : 0;
    static std::string why;
    why = strf("no replacement for %s, called from %08X", host::describe(target).c_str(), caller);
    trap(target, why.c_str());
}

void call_unlifted(Context& c, UnliftedSite& site) {
    if (const auto* hle = static_cast<const host::Hle*>(site.known.load(std::memory_order_relaxed))) [[likely]] {
        host::g_last_call.store(hle->name, std::memory_order_relaxed);
        hle->fn(c);
        return;
    }
    // Found once and kept, as its node stays put; not with QILIN_TRACE_HLE,
    // whose lines the call by address writes.
    if (!trace_hle())
        if (const auto it = host::registry().find(site.target); it != host::registry().end())
            site.known.store(&it->second, std::memory_order_relaxed);
    call_unlifted(c, site.target);
}

uint32_t mmio_read32(uint32_t addr, uint32_t at) {
    const auto it = host::mmio().find(addr);
    if (it == host::mmio().end() || !it->second.read) {
        static std::string why;
        why = strf("read of device register %08X, which isn't modelled", addr);
        trap(at, why.c_str());
    }
    return it->second.read();
}

void mmio_write32(uint32_t addr, uint32_t value, uint32_t at) {
    (void)value;
    static std::string why;
    why = strf("write to device register %08X, which isn't modelled", addr);
    trap(at, why.c_str());
}

[[noreturn]] void trap(uint32_t guest_addr, const char* why) {
    qilin::finish_log();
    say_build_line(stderr);
    std::string said = strf("qilin: stopped at %08X: %s\n", guest_addr, why);
    if (const Context* c = host::g_current) {
        said += strf("  eax %08X ecx %08X edx %08X ebx %08X esp %08X ebp %08X esi %08X edi %08X\n", c->eax, c->ecx, c->edx, c->ebx, c->esp,
                     c->ebp, c->esi, c->edi);
        // Which guest thread was running (the KPCR's CurrentThread, its
        // ETHREAD's UniqueThread): the number the log's "thread N started"
        // lines give it. Read by hand, as a checked access could stop again.
        const auto word = [c](uint32_t a, uint32_t& v) {
            if (!c->mem || uint64_t(a) + 4 > c->mem_size) return false;
            std::memcpy(&v, c->mem + a, 4);
            return true;
        };
        uint32_t thread = 0, id = 0;
        if (c->fs_base && word(c->fs_base + 0x28, thread) && thread && word(thread + 0x12C, id) && id)
            said += strf("  on guest thread %u\n", id);
    }
    std::fwrite(said.data(), 1, said.size(), stderr);
    const std::string_view report = host::trouble_report();
    std::fwrite(report.data(), 1, report.size(), stderr);
    std::fflush(stderr);
    // The files the game wrote, closed, and the save history's copies still
    // queued, written: a save the game has just begun rewriting is otherwise
    // lost with its copy (kernel_io.cpp's Closer).
    // (Before the stop is shown, which waits for the player.)
    host::finish_file_work();
    qilin::g_stop_details = said;
    qilin::report_fatal(strf("Stopped at %08X: %s", guest_addr, why).c_str());  // shown in a box (fatal.hpp)
    std::_Exit(3);  // other guest threads may be blocked: no static destructors
}

}  // namespace qilin::rt

namespace qilin::host {
namespace {
std::vector<void (*)(rt::Context&)>& idle_hooks() {
    static std::vector<void (*)(rt::Context&)> v;
    return v;
}
}  // namespace

void add_idle_hook(void (*hook)(rt::Context&)) { idle_hooks().push_back(hook); }

void idle(rt::Context& c) {
    static auto last = clock::now();
    const auto now = clock::now();
    if (now - last < std::chrono::milliseconds(16)) return;
    last = now;
    for (auto hook : idle_hooks()) hook(c);
}

}  // namespace qilin::host
