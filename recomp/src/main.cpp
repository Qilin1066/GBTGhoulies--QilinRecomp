#include "command_line.hpp"
// qilin: Grabbed by the Ghoulies static recompiler (work in progress).
//
// <game> is your copy: a disc image (.iso/.xiso, the Xbox DVD file system),
// an extracted disc's folder, or its default.xbe.
//
//   qilin info     <game> [--json out.json]   XBE headers, sections, libraries, kernel imports, SHA-256
//   qilin imports  <game>                     the kernel functions it imports, by name
//   qilin disc     <image>                    the files on a disc image
//   qilin extract  <image> --out <dir> [--only <path>]
//   qilin extract  <image> --size              how many bytes its files are
//                                             files from a disc image (outside the repo, or an ignored folder)
//   qilin cfg      <game> [--json out.json]   function discovery + control flow, summary
//   qilin align    <game>                     how directly-called functions are aligned, per code section
//   qilin suspects <game>                     kept functions with problems, for review
//   qilin insns    <game> [--linear] [-o out] instruction listing for the LLVM cross-check
//   qilin lift     <game> --out <dir> [--range lo-hi] [--only addr[,addr...]] [--inline n]
//                                             lift to C++ (generated code: never commit it)
//   qilin image    <game> <out.bin>           flat guest image (for the differential tests)
//   qilin coverage <game> [--list]            byte accounting: code / tables / padding / unknown
//   qilin xdk-symbols <game>                  the XDK symbols XbSymbolDatabase finds (any build)
//   qilin anchors  <game>                     anchors.inc for the pinned build: how each recorded
//                                             address is found in another (game.hpp, shape.hpp)
//   qilin identify <disc folder> --json [--build <title>] [--allow-disc-image]
//                                             what the player's extracted disc (or with
//                                             --allow-disc-image a disc image) is, as one JSON
//                                             object (identify.hpp): exit 0 the supported build,
//                                             3 another game or release, 2 unreadable
//
// Every command that reads the executable refuses a build other than the
// supported one (build.hpp's SHA-256) unless given --any-build, which reads
// it with none of game.hpp's facts. `lift` of another release build.hpp
// describes (unchecked: known by its certificate) finds what it can of it by
// shape and stops naming what it couldn't (build_facts.hpp).
// Exit status is non-zero on any error; nothing fails silently.
#include <array>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "build_facts.hpp"
#include "cfg.hpp"
#include "decoder.hpp"
#include "game.hpp"
#include "game_file.hpp"
#include "identify.hpp"
#include "json.hpp"
#include "lifter.hpp"
#include "sha256.hpp"
#include "xbe.hpp"
#include "xdk_scan.hpp"
#include "xiso.hpp"

#ifndef QILIN_VERSION
#define QILIN_VERSION "unknown"
#endif

using namespace qilin;
using game::Range;
using game::Replaced;

namespace {

// Everything specific to the game's build is in game.hpp, and applies only
// to that build: another executable (--any-build) gets none of it.
bool g_supported = false;
std::optional<FoundBuild> g_relocated;
std::vector<Range> g_libraries, g_lifted_regions;
std::vector<Replaced> g_natives, g_replaced;
std::vector<uint32_t> g_startup_roots, g_lifted_library_functions;

uint32_t code_address(uint32_t reference) {
    return g_relocated ? g_relocated->code_addresses.at(reference) : reference;
}

void configure_relocated_layout() {
    for (const auto& [lo, hi] : g_relocated->libraries) g_libraries.push_back({lo, hi});
    for (const auto& region : g_relocated->text_regions)
        if (region.lifted && region.name != "eh-funclets") g_lifted_regions.push_back({region.lo, region.hi});
    for (auto f : game::kNative) g_natives.push_back({code_address(f.addr), f.why});
    for (auto f : game::kReplaced) g_replaced.push_back({code_address(f.addr), f.why});
    for (uint32_t a : game::kStartupRoots) g_startup_roots.push_back(code_address(a));
    for (uint32_t a : game::kLiftedLibraryFunctions) g_lifted_library_functions.push_back(code_address(a));
}

CfgConfig cfg_config(const Xbe& xbe) {
    CfgConfig c = game::cfg_config(xbe, g_supported);
    if (!g_relocated) return c;
    c.text_regions = g_relocated->text_regions;
    c.dataptr_lo = c.text_regions.front().lo;
    c.dataptr_hi = code_address(game::kDataPointers.hi);
    c.aligned_regions.clear();
    for (const Range& region : g_lifted_regions) c.aligned_regions.emplace_back(region.lo, region.hi);
    c.lib_dataptr_lo = g_libraries[5].lo;
    c.lib_dataptr_hi = g_libraries[5].hi;
    c.entries = g_startup_roots;
    c.entries.insert(c.entries.end(), g_lifted_library_functions.begin(), g_lifted_library_functions.end());
    c.library_tables = {{code_address(0x165C00), code_address(0x1707B0)}};
    // These floating-point table words keep their numerical values across builds.
    return c;
}

template <typename T>
const std::vector<T>& only_supported(const std::vector<T>& v) {
    static const std::vector<T> none;
    return g_supported ? v : none;
}
const std::vector<Range>& libraries() { return g_relocated ? g_libraries : only_supported(game::kLibraries); }
const std::vector<Replaced>& natives() { return g_relocated ? g_natives : only_supported(game::kNative); }
const std::vector<Replaced>& replaced_functions() { return g_relocated ? g_replaced : only_supported(game::kReplaced); }
const std::vector<uint32_t>& startup_roots() { return g_relocated ? g_startup_roots : only_supported(game::kStartupRoots); }
const std::vector<uint32_t>& lifted_library_functions() { return g_relocated ? g_lifted_library_functions : only_supported(game::kLiftedLibraryFunctions); }
const std::vector<Range>& lifted_regions() { return g_relocated ? g_lifted_regions : only_supported(game::kLiftedRegions); }

bool is_native(uint32_t a) { return std::ranges::any_of(natives(), [&](const Replaced& r) { return r.addr == a; }); }

// Xbox kernel exports by ordinal (third_party/nxdk, CC0).
struct KernelExport {
    uint16_t ordinal;
    std::string_view name;
    uint8_t arg_bytes;
    bool data, fastcall;
};
constexpr KernelExport kKernelExports[] = {
#include "host/kernel_exports.inc"
};
const KernelExport* kernel_export(uint32_t ordinal) {
    for (const KernelExport& e : kKernelExports)
        if (e.ordinal == ordinal) return &e;
    return nullptr;
}

struct Failure {
    std::string message;
};

int usage() {
    std::print(stderr,
               "qilin " QILIN_VERSION "\n"
               "usage (<game>: a disc image, an extracted disc's folder, or its default.xbe):\n"
               "  qilin info     <game> [--json out.json]\n"
               "  qilin imports  <game>\n"
               "  qilin disc     <image>\n"
               "  qilin extract  <image> --out <dir> [--only <path>]\n"
               "  qilin extract  <image> --size\n"
               "  qilin cfg      <game> [--json out.json]\n"
               "  qilin align    <game>\n"
               "  qilin suspects <game>\n"
               "  qilin insns    <game> [--linear] [-o out.txt]\n"
               "  qilin lift     <game> --out <dir> [--range lo-hi] [--only addr[,addr...]] [--inline n]\n"
               "  qilin image    <game> <out.bin>\n"
               "  qilin coverage <game> [--list]   (exit 3 while any lifted byte is unaccounted for)\n"
               "  qilin xdk-symbols <game>\n"
               "  qilin anchors  <game>\n"
               "  qilin identify <disc folder> --json [--build <title>] [--allow-disc-image]\n"
               "  qilin --version | --help\n"
               "  --any-build: read an executable that is not the supported build\n"
               "exit status: 0 done, 1 an error, 2 a usage error, 3 a check failed, 4 not the supported build\n");
    return 2;
}

std::optional<std::string_view> opt(std::span<const std::string_view> a, std::string_view name) {
    for (size_t i = 0; i + 1 < a.size(); ++i)
        if (a[i] == name) return a[i + 1];
    return std::nullopt;
}
bool flag(std::span<const std::string_view> a, std::string_view name) { return std::ranges::contains(a, name); }

std::optional<uint32_t> parse_hex(std::string_view s) {
    if (s.starts_with("0x") || s.starts_with("0X")) s.remove_prefix(2);
    uint32_t v = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v, 16);
    if (ec != std::errc{} || p != s.data() + s.size()) return std::nullopt;
    return v;
}

// Addresses with commas between them; nullopt if any isn't one.
std::optional<std::vector<uint32_t>> parse_addresses(std::string_view s) {
    std::vector<uint32_t> out;
    for (size_t at = 0; at <= s.size();) {
        const size_t comma = std::min(s.find(',', at), s.size());
        const auto v = parse_hex(s.substr(at, comma - at));
        if (!v) return std::nullopt;
        out.push_back(*v);
        at = comma + 1;
    }
    return out;
}

std::optional<uint32_t> parse_dec(std::string_view s) {
    uint32_t v = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v, 10);
    if (ec != std::errc{} || p != s.data() + s.size()) return std::nullopt;
    return v;
}

constexpr std::array<std::string_view, 13> kCommands = {"info",  "imports", "disc",     "extract",     "cfg",    "align", "suspects",
                                                       "insns", "lift",    "image",    "coverage",    "xdk-symbols", "anchors"};

std::optional<std::string> validate_command(std::string_view command, std::span<const std::string_view> args) {
    if (!std::ranges::contains(kCommands, command)) return "unknown command: " + std::string(command);
    std::set<std::string_view> seen;
    size_t positional = 0;
    for (size_t i = 0; i < args.size(); ++i) {
        const auto a = args[i];
        const bool takes_value = a == "--out" || a == "--json" || a == "--range" || a == "--only" || a == "--inline" || a == "-o";
        const bool allowed = (a == "--any-build" && command != "disc" && command != "extract") ||
            (a == "--json" && (command == "info" || command == "cfg")) ||
            (a == "--out" && (command == "lift" || command == "extract")) ||
            ((a == "--range" || a == "--inline") && command == "lift") ||
            (a == "--only" && (command == "lift" || command == "extract")) ||
            (a == "--size" && command == "extract") ||
            ((a == "-o" || a == "--linear") && command == "insns") || (a == "--list" && command == "coverage");
        if (a.starts_with('-')) {
            if (!allowed) return "unsupported option for " + std::string(command) + ": " + std::string(a);
            if (!seen.insert(a).second) return "duplicate option: " + std::string(a);
            if (takes_value) {
                if (++i >= args.size() || args[i].empty() || args[i].starts_with('-')) return "missing value for " + std::string(a);
                if (a == "--inline" && !parse_dec(args[i])) return "invalid inline limit";
                if (a == "--only" && command == "lift" && !parse_addresses(args[i])) return "invalid function address";
                if (a == "--range") {
                    const auto dash = args[i].find('-');
                    const auto lo = parse_hex(args[i].substr(0, dash));
                    const auto hi = dash == std::string_view::npos ? std::nullopt : parse_hex(args[i].substr(dash + 1));
                    if (!lo || !hi || *lo >= *hi) return "range must have increasing hexadecimal bounds";
                }
            }
        } else if (command != "image" || a.empty() || ++positional > 1) return "unexpected positional argument";
    }
    if (seen.contains("--size") && seen.size() > 1) return "--size goes with no other option";
    if ((command == "extract" || command == "lift") && !seen.contains("--out") && !seen.contains("--size")) return "--out is required";
    if (command == "image" && positional != 1) return "image requires one output path";
    if (command == "lift" && seen.contains("--range") && seen.contains("--only")) return "--range and --only are mutually exclusive";
    return {};
}

// The game's own files, as given (the path, and an extracted disc's
// default.xbe): an output path naming one of them (`qilin info default.xbe
// --json default.xbe`) is refused rather than written over.
std::vector<std::filesystem::path> g_inputs;
void refuse_input(const std::filesystem::path& out) {
    for (const std::filesystem::path& in : g_inputs) {
        std::error_code ec;
        if (std::filesystem::equivalent(out, in, ec))
            throw Failure{"refusing to write over the game's own file " + qilin::utf8_path(out) + ": choose another output path"};
    }
}

// A file whose text is unchanged is left alone, so a build after an update
// recompiles only what the update changed.
void write_file(const std::filesystem::path& path, std::string_view s) {
    refuse_input(path);
    {
        std::ifstream old(path, std::ios::binary | std::ios::ate);
        if (old && old.tellg() == std::streamoff(s.size())) {
            old.seekg(0);
            std::array<char, 16384> bytes;
            std::string_view remaining = s;
            while (!remaining.empty()) {
                const size_t size = std::min(bytes.size(), remaining.size());
                if (!old.read(bytes.data(), std::streamsize(size)) ||
                    std::string_view(bytes.data(), size) != remaining.substr(0, size))
                    break;
                remaining.remove_prefix(size);
            }
            if (remaining.empty() && old) return;
        }
    }
    std::ofstream f(path, std::ios::binary);
    if (!f) throw Failure{"cannot write " + qilin::utf8_path(path)};
    // The last bytes reach the file at the close: a full disk shows there or
    // in the write, and a cut-off generated file would otherwise fail later,
    // in the compiler.
    f.write(s.data(), std::streamsize(s.size()));
    f.close();
    if (!f) throw Failure{"cannot finish writing " + qilin::utf8_path(path) + " (is the disk full?)"};
}

using File = std::unique_ptr<FILE, int (*)(FILE*)>;
File open_out(std::optional<std::string_view> path) {
    if (!path) return File(stdout, [](FILE*) { return 0; });
    refuse_input(qilin::native_path(*path));  // (before "wb" empties it)
#ifdef _WIN32
    FILE* f = _wfopen(qilin::native_path(*path).c_str(), L"wb");
#else
    FILE* f = std::fopen(std::string(*path).c_str(), "wb");
#endif
    if (!f) throw Failure{std::format("cannot write {}", *path)};
    return File(f, &std::fclose);
}

// One line per instruction: "addr len bytes mnemonic<TAB>intel text".
void emit(FILE* out, const Decoder& dec, const Insn& i) {
    std::string hex;
    for (uint8_t b : dec.bytes(i)) std::format_to(std::back_inserter(hex), "{:02x}", b);
    std::println(out, "{:08x} {} {} {}\t{}", i.addr, i.len, hex, Decoder::mnemonic_name(i.mnem), dec.format(i));
}

// The reasons a lifted function could reach a replaced one: a direct call or
// tail call, or its address as an immediate or displacement (a function
// pointer for an indirect call). A data section holding the address could
// feed an indirect call from anywhere, so that counts too.
std::vector<std::string> check_replaced(const Xbe& xbe, Decoder& dec, const Cfg& cfg, std::span<const Function> lifted) {
    std::vector<std::string> out;
    for (const Replaced& r : replaced_functions()) {
        if (!cfg.functions().contains(r.addr)) out.push_back(std::format("{:08X} is no longer a function", r.addr));
        for (const Function& fn : lifted) {
            const uint32_t a = fn.start;
            if (fn.calls.contains(r.addr) || fn.tails.contains(r.addr))
                out.push_back(std::format("{:08X} calls or tail-calls {:08X}", a, r.addr));
            for (uint32_t ia : fn.insns) {
                const Insn* i = dec.decode(ia);
                for (int k = 0; i && k < i->nops; ++k) {
                    const Operand& o = i->op[k];
                    if ((o.kind == Operand::Kind::Imm && !o.imm_relative && uint32_t(o.imm) == r.addr) ||
                        (o.kind == Operand::Kind::Mem && uint32_t(o.disp) == r.addr))
                        out.push_back(std::format("{:08X} refers to {:08X} at {:08X}", a, r.addr, ia));
                }
            }
        }
        for (const XbeSection& s : xbe.sections) {
            if (s.code) continue;
            for (uint32_t va = s.va; va + 4 <= s.file_end(); ++va)
                if (xbe.u32(va) == r.addr) out.push_back(std::format("{:08X} is stored in {} at {:08X}", r.addr, s.name, va));
        }
    }
    return out;
}

// game.hpp's start-up roots and lifted library functions must each be a
// function's entry (the CFG seeds them: CfgConfig::entries). One that isn't
// would be left out of the lift without a word, so each is named: an address
// inside another function (a label of it, not an entry), or not code.
std::vector<std::string> check_declared_entries(const Cfg& cfg) {
    std::vector<std::string> out;
    std::set<uint32_t> declared(startup_roots().begin(), startup_roots().end());
    declared.insert(lifted_library_functions().begin(), lifted_library_functions().end());
    for (uint32_t a : declared) {
        if (cfg.functions().contains(a) || is_native(a)) continue;
        std::string where = "no function's code";
        for (auto& [s0, fn] : cfg.functions())
            if (a >= fn.lo && a < fn.hi && std::ranges::binary_search(fn.insns, a)) {
                where = std::format("an instruction of the function at {:08X}", s0);
                break;
            }
        out.push_back(std::format("{:08X} (game.hpp's start-up roots or lifted library functions) isn't a function's entry: it is {}", a, where));
    }
    return out;
}

// Library (CRT, XAPI) functions reachable from `from` and the start-up
// roots: direct calls and tail calls, and function addresses as immediates or
// displacements (pointers for indirect calls), followed transitively; plus
// every library function whose address is stored in a data section (the
// CRT's own pointer tables, such as the floating-point formatting hooks
// printf calls through). Natively replaced functions aren't followed.
std::vector<uint32_t> library_closure(const Xbe& xbe, Decoder& dec, const Cfg& cfg, std::span<const uint32_t> from) {
    const auto& fns = cfg.functions();
    auto in_lib = [](uint32_t a) {
        return std::ranges::any_of(libraries(), [&](const Range& r) { return a >= r.lo && a < r.hi; }) ||
               std::ranges::contains(lifted_library_functions(), a);
    };
    // A function both in a lifted region and a library's list is lifted once.
    const std::set<uint32_t> already_lifted(from.begin(), from.end());
    std::set<uint32_t> seen;
    std::vector<uint32_t> work;
    auto add = [&](uint32_t t) {
        if (in_lib(t) && !already_lifted.contains(t) && !is_native(t) && fns.contains(t) && seen.insert(t).second) work.push_back(t);
    };
    for (uint32_t r : startup_roots()) add(r);
    auto refs = [&](const Function& fn) {
        for (uint32_t t : fn.calls) add(t);
        for (uint32_t t : fn.tails) add(t);
        for (uint32_t ia : fn.insns) {
            const Insn* i = dec.decode(ia);
            for (int k = 0; i && k < i->nops; ++k) {
                const Operand& o = i->op[k];
                if (o.kind == Operand::Kind::Imm && !o.imm_relative) add(uint32_t(o.imm));
                if (o.kind == Operand::Kind::Mem) add(uint32_t(o.disp));
            }
        }
    };
    for (uint32_t a : from) refs(fns.at(a));
    for (const XbeSection& s : xbe.sections) {
        if (s.code) continue;
        for (uint32_t va = s.va; va + 4 <= s.file_end(); ++va) add(xbe.u32(va));
    }
    while (!work.empty()) {
        const uint32_t a = work.back();
        work.pop_back();
        refs(fns.at(a));
    }
    return {seen.begin(), seen.end()};
}

// Whether lifted text uses what guest.hpp leaves out under QILIN_LIFTED_SCALAR:
// MMX and packed SSE. (One missed here wouldn't compile.)
bool uses_vectors(std::string_view text) {
    static constexpr std::string_view kVectors[] = {"rt::mmx::", "rt::addps", "rt::subps", "rt::mulps", "rt::divps", "rt::minps", "rt::maxps", "rt::shufps"};
    return std::ranges::any_of(kVectors, [&](std::string_view name) { return text.contains(name); });
}

// Indirect calls (about 1,550 sites in the game, most of them C++ virtual
// calls) look their target up at run time. A binary search of the sorted
// table takes about 13 dependent, badly predicted steps; this is an
// open-addressed hash of the same entries (Fibonacci hashing, linear
// probing, at most half full), so a lookup is usually one probe. Written
// into table.cpp with the lookup itself, and with dispatch_miss, which an
// indirect call site's own cache (gen::dispatch in guest.hpp) calls when it
// misses. From SimpsonsRoadRage--QilinRecomp.
std::string dispatch_table(std::span<const uint32_t> fns) {
    int bits = 1;
    while ((size_t(1) << bits) < 2 * fns.size()) ++bits;
    const uint32_t slots = uint32_t(1) << bits, mask = slots - 1;
    auto home = [&](uint32_t a) { return uint32_t(a * 0x9E3779B1u) >> (32 - bits); };
    std::vector<uint32_t> slot(slots, 0);
    uint32_t longest = 0;
    for (uint32_t a : fns) {
        uint32_t h = home(a), probes = 1;
        while (slot[h]) h = (h + 1) & mask, ++probes;
        slot[h] = a;
        longest = std::max(longest, probes);
    }
    std::string out = std::format(
        "\n// Indirect calls: an open-addressed hash of the same entries ({} slots, Fibonacci\n"
        "// hashing, linear probing; the longest lookup of a lifted function takes {} probes).\n"
        "namespace {{\nconst Entry kSlots[] = {{\n",
        slots, longest);
    for (uint32_t h = 0; h < slots; ++h) {
        if (slot[h]) out += std::format("    {{0x{:08X}u, {}}},\n", slot[h], Lifter::name(slot[h]));
        else out += "    {},\n";
    }
    out += std::format(
        "}};\n}}  // namespace\n"
        "const Entry* lookup(uint32_t addr) {{\n"
        "    for (uint32_t h = (addr * 0x9E3779B1u) >> {}u;; h = (h + 1u) & 0x{:X}u) {{\n"
        "        const Entry& e = kSlots[h];\n"
        "        if (!e.fn) return nullptr;  // an empty slot: not lifted\n"
        "        if (e.addr == addr) return &e;\n"
        "    }}\n"
        "}}\n"
        "// An indirect call site's cache missed (gen::dispatch in guest.hpp).\n"
        "void dispatch_miss(qilin::rt::Context& c, uint32_t target, DispatchCache& cache) {{\n"
        "    if (const Entry* e = lookup(target)) {{\n"
        "        cache.store(e);\n"
        "        e->fn(c);\n"
        "    }} else {{\n"
        "        qilin::rt::call_unlifted(c, target);\n"
        "    }}\n"
        "}}\n",
        32 - bits, mask);
    return out;
}

// Functions lift independently of one another, so `qilin lift` works on
// several at once: each thread has a decoder of its own (Decoder::decode
// fills a cache) and a Lifter on it, and the caller puts the results
// together in the functions' order, so the output doesn't depend on the
// threads. The first worker is the calling thread's.
struct LiftWorker {
    std::unique_ptr<Decoder> own;  // none for the first, which uses the command's
    Lifter lifter;
};

std::vector<LiftWorker> lift_workers(const Xbe& xbe, Decoder& dec, const Conventions& conv, bool one) {
    std::vector<LiftWorker> workers;
    workers.push_back({nullptr, Lifter(dec, &conv)});
    const unsigned threads = one ? 1u : std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    while (workers.size() < threads) {
        auto own = std::make_unique<Decoder>(xbe);
        Lifter lifter(*own, &conv);
        workers.push_back({std::move(own), std::move(lifter)});
    }
    return workers;
}

// work(worker, k) for every k below n. What one throws is thrown here, once
// all have stopped. Where no thread can be started std::async runs its share
// when it is waited for, by when the calling thread has done it all.
template <typename Work>
void share(std::vector<LiftWorker>& workers, size_t n, const Work& work) {
    std::atomic<size_t> next{0};
    auto run = [&](LiftWorker& w) {
        try {
            for (size_t k; (k = next.fetch_add(1)) < n;) work(w, k);
        } catch (...) {
            next = n;
            throw;
        }
    };
    std::vector<std::future<void>> others;
    for (size_t j = 1; j < workers.size() && j < n; ++j) others.push_back(std::async(run, std::ref(workers[j])));
    std::exception_ptr failed;
    auto keep = [&](auto&& f) {
        try {
            f();
        } catch (...) {
            if (!failed) failed = std::current_exception();
        }
    };
    keep([&] { run(workers.front()); });
    for (auto& o : others) keep([&] { o.get(); });
    if (failed) std::rethrow_exception(failed);
}

int cmd_lift(const Xbe& xbe, std::span<const uint8_t> file, const game::SelectedBuild& selected, Decoder& dec, std::span<const std::string_view> args) {
    auto outdir = opt(args, "--out");
    if (!outdir) return usage();
    // What the build has where (build_facts.hpp): for the pinned build, the
    // anchors and what is derived from them checked against game.hpp; for
    // another (--any-build), its XDK symbols only. The runtime takes them
    // from gen/build.cpp.
    // (Finding them reads only the executable, and takes about as long as the
    // control flow does: the two run side by side.)
    std::future<std::expected<FoundBuild, std::string>> finding = std::async([&]() -> std::expected<FoundBuild, std::string> {
        if (g_relocated) return *g_relocated;
        if (g_supported) return find_build_facts(xbe, file, selected);
        FoundBuild symbols_only;
        symbols_only.symbols = scan_xdk_symbols(file);
        return symbols_only;
    });
    // What is lifted whole: the regions the analysis has drawn, or for another build, all of .text.
    std::vector<Range> ranges = lifted_regions();
    if (ranges.empty())
        for (const XbeSection& sec : xbe.sections)
            if (sec.name == ".text") ranges.push_back({sec.va, sec.file_end()});
    if (auto r = opt(args, "--range")) {
        auto dash = r->find('-');
        auto lo = parse_hex(r->substr(0, dash)), hi = dash == std::string_view::npos ? std::nullopt : parse_hex(r->substr(dash + 1));
        if (!lo || !hi) return usage();
        ranges = {{*lo, *hi}};
    }
    std::vector<uint32_t> only;
    if (auto o = opt(args, "--only")) {
        auto addresses = parse_addresses(*o);
        if (!addresses) return usage();
        only = std::move(*addresses);
    }
    auto replaced = [](uint32_t a) { return std::ranges::any_of(replaced_functions(), [&](const Replaced& r) { return r.addr == a; }); };
    auto wanted = [&](uint32_t a) {
        if (!only.empty()) return std::ranges::contains(only, a);
        return !replaced(a) && !is_native(a) && std::ranges::any_of(ranges, [&](const Range& r) { return a >= r.lo && a < r.hi; });
    };

    // The output folder first: a path that can't be one is said before the analysis.
    const std::filesystem::path dir = qilin::native_path(*outdir);
    {
        std::error_code ec;
        if (std::filesystem::exists(dir, ec) && !std::filesystem::is_directory(dir, ec))
            throw Failure{std::format("--out {} is a file, not a folder", *outdir)};
        std::filesystem::create_directories(dir, ec);
        if (ec) throw Failure{std::format("cannot make the output folder {}: {}", *outdir, ec.message())};
    }
    Cfg cfg(xbe, dec, cfg_config(xbe));
    cfg.run();
    auto facts = finding.get();
    if (!facts) {
        std::println(stderr, "qilin: error: {}", facts.error());
        return 3;
    }
    const FoundBuild found = std::move(*facts);
    if (auto bad = check_declared_entries(cfg); !bad.empty()) {
        for (auto& b : bad) std::println(stderr, "qilin: error: {}", b);
        return 3;
    }
    // --only names functions' entries, or they wouldn't be lifted (and the
    // output would hold none of them without a word).
    if (auto it = std::ranges::find_if(only, [&](uint32_t a) { return !cfg.functions().contains(a); }); it != only.end()) {
        std::println(stderr, "qilin: error: --only {:08X}: no function starts there (`qilin cfg --json` lists them)", *it);
        return 3;
    }
    Conventions conv = g_supported ? game::conventions() : Conventions{};
    if (g_relocated) {
        for (auto* flags : {&conv.flags_in, &conv.flags_out}) {
            const auto reference = std::exchange(*flags, {});
            for (auto [address, mask] : reference) flags->emplace(code_address(address), mask);
        }
        const auto stack_glue = std::exchange(conv.stack_glue, {});
        for (uint32_t address : stack_glue) conv.stack_glue.insert(code_address(address));
    }
    for (const auto& [name, address] : found.addresses) {
        if (name == "camera projection and frustum") {
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        } else if (name == "projection depth cap") {
            conv.camera_far_limit = address;
        }
    }
    if (g_supported && !g_relocated) {
        for (const uint32_t address : game::kShadowHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kShadowHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kTimeWorldHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kTimeWorldHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kTimeActorHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kTimeActorHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kTimeUiHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kTimeUiHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kTimeMoreHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kTimeMoreHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kComfortHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kComfortHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kPlayAsHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kPlayAsHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kScreenModelHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kScreenModelHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kLoadingHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kLoadingHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kSceneStartHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kSceneStartHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kClothHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kClothHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kUnpackHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kUnpackHooks names", address)};
            conv.before_entry.insert(address);
            conv.after_return.insert(address);
        }
        for (const uint32_t address : game::kInsteadHooks) {
            if (!cfg.functions().contains(address)) throw Failure{std::format("no function starts at {:08X}, which game.hpp's kInsteadHooks names", address)};
            conv.before_entry.insert(address);
            conv.instead.insert(address);
        }
        conv.shadow_floor = game::kShadowFloor;
        conv.shadow_cell_edges = game::kShadowCellEdges;
    }
    std::vector<LiftWorker> workers = lift_workers(xbe, dec, conv, !only.empty());
    Lifter& lifter = workers.front().lifter;

    std::vector<uint32_t> done;
    std::set<uint32_t> called;  // direct call and tail-call targets of lifted code
    std::map<std::string, int> buckets;
    std::string failures, chunk;
    std::set<uint32_t> chunk_callees;  // what the chunk's functions call or jump to by name
    int nchunk = 0, in_chunk = 0, total = 0;
    auto flush = [&] {
        if (chunk.empty()) return;
        // Nearly every file is without vector operations, and compiles sooner
        // without their headers; and each declares the functions it calls
        // (functions.hpp has the whole game's, to compile in every file).
        std::string declared;
        for (const uint32_t a : chunk_callees) declared += std::format("void {}(qilin::rt::Context&);\n", Lifter::name(a));
        if (!declared.empty()) declared += '\n';
        write_file(dir / Lifter::chunk_name(nchunk++),
                   std::string("// Generated by qilin lift. Do not edit, do not commit.\n") +
                   (uses_vectors(chunk) ? "" : "#define QILIN_LIFTED_SCALAR 1\n") +
                   "#include \"guest.hpp\"\n\n"
                   "namespace qilin::gen {\nnamespace rt = qilin::rt;\n\n" + declared + chunk + "}  // namespace qilin::gen\n");
        chunk_callees.clear();
        chunk.clear();
        in_chunk = 0;
    };
    int lib_failed = 0;
    // For the difftest, one address per line: entries inside a lifted
    // function (secondary.txt), and targets only ever jumped to
    // (tail_only.txt; some are a parent's code past a __finally block the
    // CFG split off). Those that run in another function's frame can't be
    // given that frame by a trial.
    std::string secondary;
    std::set<uint32_t> direct_calls, tail_targets;
    // Two passes: the first finds what lifts and what each function's code
    // references (Lifter::Refs); the second writes them with the registers
    // a direct callee can't touch kept in the caller's locals over the call.
    std::vector<Function> lifted;
    std::unordered_map<uint32_t, Lifter::Refs> refs;
    using First = std::expected<Lifter::Refs, LiftFailure>;  // the first pass's result: the text is written by the second
    auto first_pass = [](Lifter& l, const Function& fn) -> First {
        Lifter::Refs ref;
        if (auto r = l.lift(fn, &ref); !r) return std::unexpected(std::move(r.error()));
        return ref;
    };
    auto add_lifted = [&](uint32_t a, const Function& fn, First&& r) {
        ++total;
        if (!r) {
            failures += r.error().message() + '\n';
            buckets[r.error().category()]++;
            return false;
        }
        lifted.push_back(fn);
        refs[a] = std::move(*r);
        done.push_back(a);
        called.insert(fn.calls.begin(), fn.calls.end());
        called.insert(fn.tails.begin(), fn.tails.end());
        direct_calls.insert(fn.calls.begin(), fn.calls.end());
        tail_targets.insert(fn.tails.begin(), fn.tails.end());
        return true;
    };
    auto lift_one = [&](uint32_t a, const Function& fn) { return add_lifted(a, fn, first_pass(lifter, fn)); };
    auto lift_all = [&](const std::vector<const Function*>& fns) {  // how many didn't lift
        std::vector<First> results(fns.size());
        share(workers, fns.size(), [&](LiftWorker& w, size_t k) { results[k] = first_pass(w.lifter, *fns[k]); });
        int failed = 0;
        for (size_t k = 0; k < fns.size(); ++k) failed += !add_lifted(fns[k]->start, *fns[k], std::move(results[k]));
        return failed;
    };
    {
        std::vector<const Function*> fns;
        for (auto& [a, fn] : cfg.functions())
            if (wanted(a)) fns.push_back(&fn);
        lift_all(fns);
    }
    // The library (CRT, XAPI) functions lifted code can reach, transitively (default run only).
    size_t lib_n = 0;
    if (only.empty() && !opt(args, "--range")) {
        std::vector<uint32_t> lib = library_closure(xbe, dec, cfg, done);
        lib_n = lib.size();
        std::vector<const Function*> fns;
        for (uint32_t a : lib) fns.push_back(&cfg.functions().at(a));
        lib_failed += lift_all(fns);
        // Entries a library's table holds inside a function it lifts
        // (Cfg::table_labels: fmod's special cases sharing a tail).
        for (uint32_t t : cfg.table_labels()) {
            if (is_native(t) || std::ranges::find(done, t) != done.end()) continue;
            bool inside_lifted = false;
            for (auto& [s0, f0] : cfg.functions())
                if (t > f0.lo && t < f0.hi && std::ranges::find(done, s0) != done.end() && std::ranges::binary_search(f0.insns, t))
                    inside_lifted = true;
            if (!inside_lifted) continue;
            auto fn = cfg.entry_inside(t);
            if (!fn) continue;
            if (!lift_one(t, *fn)) ++lib_failed;
            secondary += std::format("{:08x}\n", t);
        }
        // Jumps into the middle of a lifted function (the C runtime's shared
        // exits: `call __SEH_epilog; ret` after a __finally block that the
        // CFG split off) get a function of their own from there.
        std::set<uint32_t> tried;  // each such entry once: one that doesn't lift is reported, not tried again
        for (bool more = true; more;) {
            more = false;
            std::ranges::sort(done);
            std::vector<uint32_t> missing;
            std::ranges::set_difference(called, done, std::back_inserter(missing));
            for (uint32_t t : missing) {
                if (cfg.functions().contains(t) || is_native(t) || !tried.insert(t).second) continue;
                auto fn = cfg.entry_inside(t);
                if (!fn) continue;
                bool inside_lifted = false;
                for (auto& [s0, f0] : cfg.functions())
                    if (t > f0.lo && t < f0.hi && std::ranges::binary_search(done, s0) && std::ranges::binary_search(f0.insns, t)) inside_lifted = true;
                if (!inside_lifted) continue;
                if (!lift_one(t, *fn)) ++lib_failed;
                secondary += std::format("{:08x}\n", t);
                more = true;
            }
        }
        std::ranges::sort(done);
    }
    const std::unordered_map<uint32_t, uint32_t> touched = Lifter::close(refs);
    for (LiftWorker& w : workers) w.lifter.set_touched(&touched);
    // What each function adds to esp, where proven: a direct call to one
    // computes esp after it instead of reading it back.
    const std::unordered_map<uint32_t, uint32_t> pops = lifter.stack_effects(lifted);
    for (LiftWorker& w : workers) w.lifter.set_stack(&pops);
    // Small leaves run in their callers (Lifter::Inline): each file gets a
    // copy of those its functions call, ahead of them.
    // --inline n: leaves of at most n instructions (0: none).
    size_t inline_max = Lifter::kInlineMaxInsns;
    if (auto o = opt(args, "--inline")) {
        const auto v = parse_dec(*o);
        if (!v) return usage();
        inline_max = *v;
    }
    std::unordered_map<uint32_t, Lifter::Inline> inl;
    for (const Function& fn : lifted) {
        if (!Lifter::inlinable(fn, refs.at(fn.start), &conv, inline_max)) continue;
        auto r = lifter.lift_inline(fn);
        if (!r) {
            std::println(stderr, "qilin: error: {:08X} lifted, then not as a leaf to run inline: {}", fn.start, r.error().message());
            return 3;
        }
        inl.emplace(fn.start, std::move(*r));
    }
    for (LiftWorker& w : workers) w.lifter.set_inline(&inl);
    std::set<uint32_t> chunk_inl;
    size_t inline_sites = 0;
    std::set<uint32_t> inlined_any;
    auto flush_fns = [&] {
        if (chunk.empty()) return;
        std::string copies;
        for (const uint32_t a : chunk_inl) copies += inl.at(a).text + '\n';
        chunk = copies + chunk;
        chunk_inl.clear();
        flush();
    };
    // A few files' worth of functions at a time, so that the text of only
    // those is in memory.
    constexpr size_t kFileFunctions = 200, kAtOnce = 8 * kFileFunctions;
    struct Second {
        std::expected<std::string, LiftFailure> text;
        Lifter::Refs used;
    };
    std::vector<Second> second;
    for (size_t n = 0; n < lifted.size(); ++n) {
        if (n % kAtOnce == 0) {
            second.assign(std::min(kAtOnce, lifted.size() - n), {});
            share(workers, second.size(), [&](LiftWorker& w, size_t k) { second[k].text = w.lifter.lift(lifted[n + k], &second[k].used); });
        }
        const Function& fn = lifted[n];
        auto& [r, used] = second[n % kAtOnce];
        if (!r) {
            std::println(stderr, "qilin: error: {:08X} lifted, then not with its callees' registers known: {}", fn.start, r.error().message());
            return 3;
        }
        chunk_inl.insert(used.inlined.begin(), used.inlined.end());
        chunk_callees.insert(used.callees.begin(), used.callees.end());
        inlined_any.insert(used.inlined.begin(), used.inlined.end());
        inline_sites += used.inlined.size();
        chunk += *r + '\n';
        if (++in_chunk == int(kFileFunctions)) flush_fns();
    }
    flush_fns();
    // Chunks a bigger lift wrote before (into the same folder) go, or they'd
    // be built too: lifted_NNN.cpp with any number of digits (past 999
    // chunks the names grow a digit).
    {
        std::error_code ec;
        std::vector<std::filesystem::path> stale;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            const std::string name = qilin::utf8_path(e.path().filename());
            if (const auto k = Lifter::chunk_index(name); k && *k >= nchunk) stale.push_back(e.path());
        }
        for (const auto& path : stale)
            if (std::error_code rm; !std::filesystem::remove(path, rm) && rm)
                throw Failure{std::format("cannot remove the stale chunk {}: {}", qilin::utf8_path(path), rm.message())};
    }

    // Targets without a lifted body (library code, game code that doesn't
    // lift yet) get a stub that forwards to rt::call_unlifted, so every
    // direct call links.
    std::vector<uint32_t> stubs;
    std::ranges::set_difference(called, done, std::back_inserter(stubs));
    std::string decls = "// Generated by qilin lift.\n#pragma once\n#include \"guest.hpp\"\n\nnamespace qilin::gen {\n";
    for (uint32_t a : done) decls += std::format("void {}(qilin::rt::Context&);\n", Lifter::name(a));
    decls += "// Stubs: no lifted body.\n";
    for (uint32_t a : stubs) decls += std::format("void {}(qilin::rt::Context&);\n", Lifter::name(a));
    decls += "}  // namespace qilin::gen\n";
    write_file(dir / "functions.hpp", decls);
    std::string stub_src = "// Generated by qilin lift.\n#define QILIN_LIFTED_SCALAR 1\n#include \"functions.hpp\"\n\nnamespace qilin::gen {\n";
    for (uint32_t a : stubs)
        stub_src += std::format("void {}(qilin::rt::Context& c) {{ static constinit qilin::rt::UnliftedSite site{{0x{:08X}u}}; "
                                "qilin::rt::call_unlifted(c, site); }}\n", Lifter::name(a), a);
    stub_src += "}  // namespace qilin::gen\n";
    write_file(dir / "stubs.cpp", stub_src);

    // The function table, sorted by address, and the hash indirect calls use.
    std::string table = "// Generated by qilin lift.\n#define QILIN_LIFTED_SCALAR 1\n#include \"functions.hpp\"\n\nnamespace qilin::gen {\n";
    table += "extern const Entry kFunctions[] = {\n";
    for (uint32_t a : done) table += std::format("    {{0x{:08X}u, {}}},\n", a, Lifter::name(a));
    table += std::format("    {{0u, nullptr}}}};\nextern const size_t kFunctionCount = {};\n", done.size());
    table += dispatch_table(done);
    table += "}  // namespace qilin::gen\n";
    write_file(dir / "table.cpp", table);
    write_file(dir / "build.cpp", build_tables_source(found, g_supported ? selected.build->name : std::string_view{}, sha256_hex(file)));
    write_file(dir / "failures.txt", failures);
    write_file(dir / "secondary.txt", secondary);
    std::string tail_only;
    for (uint32_t t : tail_targets)
        if (!direct_calls.contains(t) && std::ranges::binary_search(done, t)) tail_only += std::format("{:08x}\n", t);
    write_file(dir / "tail_only.txt", tail_only);
    // The build's facts the difftest needs (tools/difftest/settings.py), so
    // that it never keeps a copy of game.hpp's: the code sections, the
    // library ranges, the C runtime's hand-written conventions.
    {
        JsonWriter j(true);
        j.begin_object().key("code").begin_array();
        for (const XbeSection& sec : xbe.sections)
            if (sec.code) j.begin_object().kv("name", sec.name).kv("lo", sec.va).kv("hi", sec.end()).end_object();
        j.end_array().key("libraries").begin_array();
        for (const Range& lib : libraries()) j.begin_array().value(lib.lo).value(lib.hi).end_array();
        j.end_array();
        auto addrs = [&](std::string_view name, const std::set<uint32_t>& set) {
            j.key(name).begin_array();
            for (uint32_t addr : set) j.value(addr);
            j.end_array();
        };
        auto masks = [&](std::string_view name, const std::map<uint32_t, uint8_t>& map) {
            j.key(name).begin_array();
            for (auto [addr, mask] : map) j.begin_array().value(addr).value(mask).end_array();
            j.end_array();
        };
        addrs("stack_glue", conv.stack_glue);
        addrs("returns_past_caller", conv.returns_past_caller);
        masks("flags_in", conv.flags_in);
        masks("flags_out", conv.flags_out);
        j.end_object();
        write_file(dir / "conventions.json", j.str() + '\n');
    }


    std::println("lifted {} of {} functions ({} call targets without a lifted body get stubs)", done.size(), total, stubs.size());
    if (lib_n) std::println("  {} of them are C runtime, XAPI, XACT, XGraphics, D3DX, DirectSound-helper and D3D-resource functions that lifted code can reach", lib_n);
    std::println("  {} small leaves run inline at {} calls ({} could)", inlined_any.size(), inline_sites, inl.size());
    std::println("  {} functions return with esp moved by a proven amount", pops.size());
    if (lib_failed) {
        std::println(stderr, "qilin: error: {} reachable library functions don't lift (see failures.txt)", lib_failed);
        return 3;
    }
    if (only.empty()) {
        size_t n = 0;
        for (const Replaced& r : replaced_functions())
            n += std::ranges::any_of(ranges, [&](const Range& g) { return r.addr >= g.lo && r.addr < g.hi; });
        if (n) std::println("  {} functions in these regions belong to a replaced library and aren't lifted", n);
        if (auto bad = check_replaced(xbe, dec, cfg, lifted); !bad.empty()) {
            for (auto& b : bad) std::println(stderr, "qilin: error: a replaced function is reachable from lifted code: {}", b);
            return 3;
        }
    }
    std::vector<std::pair<int, std::string>> rs;
    for (auto& [w, n] : buckets) rs.emplace_back(n, w);
    std::ranges::sort(rs, std::greater{});
    for (auto& [n, w] : rs | std::views::take(25)) std::println("  {:5}  {}", n, w);
    return 0;
}

int cmd_disc(const std::string& path) {
    auto iso = Xiso::open(path);
    if (!iso) throw Failure{path + ": " + iso.error()};
    uint64_t total = 0;
    size_t nfiles = 0;
    for (const XisoFile& f : iso->files()) {
        if (f.directory) {
            std::println("{:>12}  {}/", "", f.path);
        } else {
            std::println("{:>12}  {}", f.size, f.path);
            total += f.size;
            ++nfiles;
        }
    }
    std::println("{} files, {} bytes; the game partition starts at {:#x}", nfiles, total, iso->partition_offset());
    return 0;
}

int cmd_extract(const std::string& path, std::span<const std::string_view> args) {
    if (std::ranges::contains(args, std::string_view("--size"))) {
        // For the launcher, short of room: the image itself is mostly larger.
        const auto disc = Xiso::open(path);
        if (!disc) throw Failure{path + ": " + disc.error()};
        uint64_t bytes = 0;
        for (const XisoFile& file : disc->files())
            if (!file.directory) bytes += file.size;
        std::println("{}", bytes);
        return 0;
    }
    auto outdir = opt(args, "--out");
    if (!outdir) return usage();
    auto iso = Xiso::open(path);
    if (!iso) throw Failure{path + ": " + iso.error()};
    const std::filesystem::path root = native_path(*outdir);
    const auto extracted = extract_xiso(*iso, native_path(path), root, opt(args, "--only").value_or(""));
    if (!extracted) throw Failure{path + ": " + extracted.error()};
    std::println("extracted {} files, {} bytes, to {}", extracted->files, extracted->bytes, utf8_path(root));
    return 0;
}

// The launcher's contract (identify.hpp): JSON whatever happens, and only
// exit codes 0, 3 and 2.
int cmd_identify(int argc, char** argv) {
    std::optional<std::string> path, build;
    bool json = false, allow_disc_image = false;
    std::string problem;
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--allow-disc-image") allow_disc_image = true;
        else if (a == "--build" && i + 1 < argc) build = argv[++i];
        else if (a == "--build") {
            if (problem.empty()) problem = "identify: --build needs a build's title";
        }
        else if (!a.starts_with("-") && !path) path = std::string(a);
        else if (problem.empty()) problem = std::format("identify: unexpected argument {}", a);
    }
    // The first problem is the one told (an empty name is no folder).
    if (problem.empty() && (!path || path->empty()))
        problem = allow_disc_image ? "identify takes one disc image or folder" : "identify takes one folder";
    if (problem.empty() && !json) problem = "identify needs --json";
    Identity id;
    if (!problem.empty()) {
        id.message = problem;
    } else {
        try {
            id = identify(qilin::native_path(*path), build.value_or(""), kGhoulies, allow_disc_image);
        } catch (const std::exception& e) {
            id = Identity{};
            id.message = std::format("The recompiler failed: {}.", e.what());
        }
    }
    std::print("{}", to_json(id));
    std::fflush(stdout);
    return id.code;
}

int run(std::string_view cmd, const std::string& path, std::span<const std::string_view> args) {
    if (cmd == "disc") return cmd_disc(path);
    if (cmd == "extract") return cmd_extract(path, args);
    {
        const std::filesystem::path given = existing_any_case(native_path(path));
        g_inputs.push_back(given);
        std::error_code ec;
        if (std::filesystem::is_directory(given, ec))
            if (const auto executable = find_extracted_xbe(given); executable && !executable->empty()) g_inputs.push_back(*executable);
    }
    auto bytes = load_game_executable(path);
    if (!bytes) throw Failure{bytes.error()};
    const std::vector<uint8_t>& file = *bytes;
    auto loaded = Xbe::parse(file);
    if (!loaded) {
        std::println(stderr, "qilin: error: {}: {}", path, loaded.error());
        return 1;
    }
    const Xbe& xbe = *loaded;
    const std::string hash = sha256_hex(file);
    // The build description (build.hpp): by hash, then by certificate.
    const game::SelectedBuild selected = game::select_build(hash, xbe.cert.title_id, xbe.cert.region, xbe.timestamp);
    const bool recorded = !game::kSha256.empty(), supported = selected.match == game::BuildMatch::Pinned;
    g_supported = supported;
    if (cmd == "xdk-symbols") {
        std::print("{}", xdk_symbol_lines(scan_xdk_symbols(file)));
        return 0;
    }
    const bool any_build = flag(args, "--any-build");
    if (cmd == "lift" && selected.match == game::BuildMatch::Unchecked && !any_build) {
        // Found by shape as far as it goes, then stopped, naming the rest.
        auto facts = find_build_facts(xbe, file, selected);
        std::println(stderr, "qilin: error: {}", facts ? std::string("a build without a complete description lifted") : facts.error());
        std::println(stderr, "  To pin it (build.hpp's kBuilds): SHA-256 {}, timestamp {}, title ID {:08X}, regions {}.", hash, xbe.timestamp,
                     xbe.cert.title_id, xbe.cert.region);
        return 3;
    }
    if (recorded && !supported && !any_build) {
        std::println(stderr,
                     "qilin: error: this is not the supported build of {}.\n"
                     "  its SHA-256: {}\n",
                     game::kTitle, hash);
        for (const auto& release : game::kBuilds)
            if (release.pinned()) std::println(stderr, "  {}: {}", release.name, release.sha256);
        if (selected.match == game::BuildMatch::Unchecked)
            std::println(stderr, "  By its certificate it is {}, which this port doesn't pin yet: `qilin lift` reports what it finds of it.",
                         selected.build->title);
        return 4;
    }
    if (cmd == "anchors") {
        if (!supported || !selected.build->reference_layout) {
            std::println(stderr, "qilin: error: anchors are made from the pinned build only");
            return 4;
        }
        auto text = make_anchors(xbe, file);
        if (!text) {
            std::println(stderr, "qilin: error: {}", text.error());
            return 3;
        }
        std::print("{}", *text);
        return 0;
    }
    if (supported && !selected.build->reference_layout && cmd != "info" && cmd != "imports" && cmd != "image") {
        auto facts = find_build_facts(xbe, file, selected);
        if (!facts) throw Failure{facts.error()};
        g_relocated = std::move(*facts);
        configure_relocated_layout();
    }
    if (cmd == "info") {
        const std::string js = xbe.to_json();
        if (auto p = opt(args, "--json")) write_file(native_path(*p), js);
        std::println("{}", js);
        std::println("file size: {} bytes", file.size());
        std::println("sha256: {}", hash);
        std::println("build: {}", supported ? "the supported build" : recorded ? "NOT the supported build" : "no supported build is recorded yet (build.hpp)");
        if (selected.build)
            std::println("build description: {} ({})", selected.build->title, supported ? "pinned" : "known by its certificate, not officially supported");
        return 0;
    }
    if (cmd == "imports") {
        int unknown = 0;
        for (size_t k = 0; k < xbe.kernel_imports.size(); ++k) {
            const uint32_t ord = xbe.kernel_imports[k];
            const KernelExport* e = kernel_export(ord);
            if (!e) ++unknown;
            std::println("{:08x}  {:3}  {}{}", xbe.kthunk + 4 * uint32_t(k), ord, e ? e->name : std::string_view("UNKNOWN ORDINAL"),
                         e && e->data ? "  (data)" : "");
        }
        std::println("{} kernel imports", xbe.kernel_imports.size());
        if (unknown) {
            std::println(stderr, "qilin: error: {} imports have ordinals the kernel does not export", unknown);
            return 3;
        }
        return 0;
    }
    if (cmd == "image") {
        if (args.empty()) return usage();
        auto img = xbe.image();
        const auto output = std::ranges::find_if(args, [](std::string_view a) { return a != "--any-build"; });
        write_file(native_path(*output), std::string_view(reinterpret_cast<const char*>(img.data()), img.size()));
        std::println("base {:08x} size {}", xbe.base, img.size());
        return 0;
    }
    Decoder dec(xbe);
    if (cmd == "align") {
        // Where directly-called functions start, modulo 16, per code section:
        // what game.hpp's aligned regions are drawn from.
        Cfg cfg(xbe, dec, cfg_config(xbe));
        cfg.run();
        std::set<uint32_t> called;
        for (auto& [a, fn] : cfg.functions()) called.insert(fn.calls.begin(), fn.calls.end());
        std::map<std::string, std::array<uint32_t, 16>> hist;
        for (uint32_t t : called)
            if (const XbeSection* sec = xbe.code_section_at(t)) ++hist[sec->name][t % 16];
        std::println("{:<10} {:>7}  {:>7} {:>7} {:>7}  {}", "section", "called", "16", "8", "4", "by address modulo 16");
        for (auto& [name, h] : hist) {
            uint32_t n = 0, a8 = 0, a4 = 0;
            std::string mods;
            for (uint32_t m = 0; m < 16; ++m) {
                n += h[m];
                if (m % 8 == 0) a8 += h[m];
                if (m % 4 == 0) a4 += h[m];
                mods += std::format(" {}", h[m]);
            }
            std::println("{:<10} {:>7}  {:>6}% {:>6}% {:>6}% {}", name, n, percent(h[0], n, 1), percent(a8, n, 1), percent(a4, n, 1), mods);
        }
        return 0;
    }
    if (cmd == "cfg") {
        Cfg cfg(xbe, dec, cfg_config(xbe));
        cfg.run();
        std::print("{}", cfg.summary());
        if (auto p = opt(args, "--json")) write_file(native_path(*p), cfg.to_json());
        return 0;
    }
    if (cmd == "suspects") {
        Cfg cfg(xbe, dec, cfg_config(xbe));
        cfg.run();
        for (auto& s : cfg.suspects()) {
            const XbeSection* sec = xbe.code_section_at(s.start);
            std::println("{:08x} {:<8} {}", s.start, sec ? sec->name : "?", s.why);
        }
        for (uint32_t c : cfg.conflicts()) std::println("{:08x} call target inside another instruction", c);
        return 0;
    }
    if (cmd == "insns") {
        File out = open_out(opt(args, "-o"));
        if (flag(args, "--linear")) {
            // Linear sweep of every code section; undecodable bytes are listed as "bad"
            // with up to 15 following bytes (within the section) so a checker can confirm.
            Insn ins;
            for (auto& s : xbe.sections) {
                if (!s.code) continue;
                for (uint32_t a = s.va, end = s.file_end(); a < end;) {
                    if (dec.decode_uncached(a, ins) && ins.end() <= end) {
                        emit(out.get(), dec, ins);
                        a = ins.end();
                    } else {
                        std::string hex;
                        for (uint32_t k = 0; k < 15 && a + k < end; ++k) std::format_to(std::back_inserter(hex), "{:02x}", xbe.u8(a + k));
                        std::println(out.get(), "{:08x} 0 {} bad\t(bad)", a, hex);
                        a += 1;
                    }
                }
            }
        } else {
            Cfg cfg(xbe, dec, cfg_config(xbe));
            cfg.run();
            for (uint32_t a : cfg.all_instructions()) emit(out.get(), dec, *dec.decode(a));
        }
        // A full disk or a closed pipe: said, not a listing cut short in silence.
        if (std::fflush(out.get()) != 0 || std::ferror(out.get())) throw Failure{std::format("cannot write {}", opt(args, "-o").value_or("the listing"))};
        return 0;
    }
    if (cmd == "coverage") {
        Cfg cfg(xbe, dec, cfg_config(xbe));
        cfg.run();
        const bool list = flag(args, "--list");
        std::println("{:<12} {:>7} {:>9} {:>8} {:>8} {:>8}  {:>8}", "region", "lifted", "code", "tables", "padding", "UNKNOWN", "accounted");
        uint64_t lifted_unknown = 0;
        for (auto& r : cfg.coverage()) {
            const uint64_t total = r.code + r.table + r.padding + r.unknown;
            std::println("{:<12} {:>7} {:>9} {:>8} {:>8} {:>8}  {:>8}%", r.name, r.lifted ? "yes" : "no", r.code, r.table,
                         r.padding, r.unknown, percent(total - r.unknown, total, 3));
            if (r.lifted) lifted_unknown += r.unknown;
            if (list && r.lifted)
                for (auto& g : r.unknown_spans) std::println("    unknown {:08x} +{}", g.addr, g.size);
        }
        std::println("unknown bytes in lifted regions: {}", lifted_unknown);
        return lifted_unknown ? 3 : 0;
    }
    if (cmd == "lift") return cmd_lift(xbe, file, selected, dec, args);
    return usage();
}

}  // namespace

int main(int argc, char** argv) {
    const qilin::CommandLine command_line(argc, argv);
    argc = command_line.count(); argv = command_line.values();
    if (argc == 2 && (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h" || std::string_view(argv[1]) == "help")) {
        usage();
        return 0;
    }
    if (argc == 2 && (std::string_view(argv[1]) == "--version" || std::string_view(argv[1]) == "version")) {
        std::println("qilin {}", QILIN_VERSION);
        return 0;
    }
    if (argc >= 2 && std::string_view(argv[1]) == "identify") return cmd_identify(argc, argv);
    if (argc == 2) {
        // What's wrong, then how it's used.
        const std::string_view command = argv[1];
        if (!std::ranges::contains(kCommands, command)) std::println(stderr, "qilin: unknown command: {}", command);
        else if (command == "disc" || command == "extract") std::println(stderr, "qilin: {} needs a disc image", command);
        else std::println(stderr, "qilin: {} needs the game: a disc image, an extracted disc's folder, or its default.xbe", command);
    }
    if (argc < 3) return usage();
    const std::vector<std::string_view> args(argv + 3, argv + argc);
    if (std::ranges::contains(kCommands, std::string_view(argv[1])) && std::string_view(argv[2]).starts_with('-')) {
        std::println(stderr, "qilin: the game comes right after the command, before {}: qilin {} <game> [options]", argv[2], argv[1]);
        return 2;
    }
    if (const auto error = validate_command(argv[1], args)) {
        std::println(stderr, "qilin: {}", *error);
        return 2;
    }
    try {
        const int code = run(argv[1], argv[2], args);
        // Standard output that couldn't be written (a full disk, a closed
        // pipe) is a failure, not a success with half the output.
        if (std::fflush(stdout) != 0 || std::ferror(stdout)) {
            std::println(stderr, "qilin: error: cannot write the output");
            return 1;
        }
        return code;
    } catch (const Failure& f) {
        std::println(stderr, "qilin: error: {}", f.message);
    } catch (const std::exception& e) {
        // std::print throws when standard output fails (a pipe its reader
        // closed, `| head`): that's the output, not qilin, going wrong.
        if (std::ferror(stdout)) std::println(stderr, "qilin: error: cannot write the output ({})", e.what());
        else std::println(stderr, "qilin: internal error: {}", e.what());
    }
    return 1;
}
