#include "build_facts.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <optional>
#include <set>

#include "decoder.hpp"
#include "game.hpp"
#include "shape.hpp"

namespace qilin {

namespace {

bool section_matches(const XbeSection& s, std::string_view name) {
    if (name.ends_with('*')) return s.name.starts_with(name.substr(0, name.size() - 1));
    return s.name == name;
}

// A library's range from its sections (game.hpp's kSectionLibraries).
std::optional<std::pair<uint32_t, uint32_t>> section_range(const Xbe& xbe, const game::SectionRange& r) {
    const auto& sections = xbe.sections;
    for (size_t k = 0; k < sections.size(); ++k) {
        if (!section_matches(sections[k], r.first)) continue;
        size_t last = k;
        while (last + 1 < sections.size() && section_matches(sections[last + 1], r.first)) ++last;
        if (r.to_next) {
            if (last + 1 >= sections.size()) return std::nullopt;
            return std::pair{sections[k].va, sections[last + 1].va};
        }
        return std::pair{sections[k].va, sections[last].end()};
    }
    return std::nullopt;
}

// Decode from the anchor so the reference must begin at an instruction boundary
// in the same code section. Data may reside in the zero-filled tail of .data.
std::optional<uint32_t> data_reference(const Xbe& xbe, const Decoder& dec, uint32_t function, const game::RuntimeData& ref) {
    const XbeSection* code = xbe.code_section_at(function);
    if (!code || ref.offset >= code->file_end() - function) return std::nullopt;

    const uint32_t site = function + ref.offset;
    Insn ins{};
    for (uint32_t pc = function;; pc = ins.end()) {
        if (!dec.decode_uncached(pc, ins) || ins.end() > code->file_end() || pc > site) return std::nullopt;
        if (pc == site) break;
        if (ins.is_ret() || ins.is_jmp() || ins.end() > site) return std::nullopt;
    }
    if (ins.mnem != ref.mnemonic || ins.address_width != 32 || ins.nops <= ref.operand || ref.operand >= ins.op.size())
        return std::nullopt;
    const Operand& operand = ins.op[ref.operand];
    if (operand.kind != Operand::Kind::Mem || operand.size != 32 || !operand.has_disp ||
        operand.base != ZYDIS_REGISTER_NONE || operand.index != ZYDIS_REGISTER_NONE || operand.seg != ZYDIS_REGISTER_DS)
        return std::nullopt;

    const uint32_t address = uint32_t(operand.disp);
    const XbeSection* data = xbe.section_at(address);
    if (!data || data->name != ref.section || data->end() - address < 4) return std::nullopt;
    return address;
}

std::string list_addresses(const std::vector<uint32_t>& a) {
    std::string out;
    for (uint32_t x : a) out += std::format("{}{:X}", out.empty() ? "" : " ", x);
    return out;
}

}  // namespace

std::expected<FoundBuild, std::string> find_build_facts(const Xbe& xbe, std::span<const uint8_t> file, const game::SelectedBuild& selected) {
    const bool pinned = selected.match == game::BuildMatch::Pinned;
    const bool reference = pinned && selected.build->reference_layout;
    FoundBuild found;
    std::vector<std::string> problems;
    found.symbols = scan_xdk_symbols(file);

    // Every anchored address has its anchor (a fact added to game.hpp
    // without one is a mistake in the project, found on the pinned build).
    std::set<uint32_t> have;
    for (const Anchor& a : game::kAnchors) have.insert(a.pinned);
    for (uint32_t a : game::anchored_addresses())
        if (!have.contains(a)) problems.push_back(std::format("{:08X} has no anchor in anchors.inc (`qilin anchors` makes them)", a));

    // The XDK the derived layouts assume.
    for (const XbeLibrary& lib : xbe.libraries)
        if (const uint16_t expected = game::xdk_build(lib.name); lib.build != expected)
            problems.push_back(std::format("its {} library is XDK build {}; the facts recorded assume {}", lib.name, lib.build, expected));

    auto patterns = game::kAnchors;
    if (selected.build && !selected.build->reference_layout) {
        // The viewport program reads the vertex shader at device +0x794 in
        // Japan/Asia. Keep the rest of the function's unique identification.
        const auto viewport = std::ranges::find(patterns, 0x173900u, &Anchor::pinned);
        viewport->pattern = "568BF18B8694070000F64004020F84????????A1????????5333DB3BC355577507BD";
    }
    const AnchorResult anchors = resolve_anchors(xbe, found.symbols, patterns, reference);
    found.code_addresses = anchors.found;
    problems.insert(problems.end(), anchors.problems.begin(), anchors.problems.end());

    // .text's regions: its own start and end, and the anchors between.
    const XbeSection* text = nullptr;
    for (const XbeSection& s : xbe.sections)
        if (s.name == ".text") text = &s;
    if (!text) return std::unexpected(std::string("the executable has no .text section"));
    const uint32_t pinned_lo = game::kTextRegions.front().lo, pinned_hi = game::kTextRegions.back().hi;
    const auto map = [&](uint32_t a) -> std::optional<uint32_t> {
        if (a == pinned_lo) return text->va;
        if (a == pinned_hi) return text->file_end();
        if (auto it = anchors.found.find(a); it != anchors.found.end()) return it->second;
        return std::nullopt;
    };
    for (const TextRegion& r : game::kTextRegions) {
        const auto lo = map(r.lo), hi = map(r.hi);
        if (!lo || !hi) continue;  // (its anchor's problem is listed)
        if (*lo >= *hi) problems.push_back(std::format("the {} region comes out empty or reversed ({:08X}-{:08X})", r.name, *lo, *hi));
        found.text_regions.push_back({r.name, *lo, *hi, r.lifted});
    }
    // The libraries: .text's regions lifted function by function (XAPI's,
    // the C runtime's), then whole sections.
    for (const TextRegion& r : found.text_regions)
        if (!r.lifted) found.libraries.emplace_back(r.lo, r.hi);
    for (const game::SectionRange& s : game::kSectionLibraries) {
        if (auto range = section_range(xbe, s)) found.libraries.push_back(*range);
        else problems.push_back(std::format("no {} section", s.first));
    }
    if (reference) {
        bool same = found.text_regions.size() == game::kTextRegions.size();
        for (size_t k = 0; same && k < found.text_regions.size(); ++k)
            same = found.text_regions[k].lo == game::kTextRegions[k].lo && found.text_regions[k].hi == game::kTextRegions[k].hi;
        if (!same) problems.push_back("the text regions derived from the anchors aren't build.hpp's");
        same = found.libraries.size() == game::kLibraries.size();
        for (size_t k = 0; same && k < found.libraries.size(); ++k)
            same = found.libraries[k] == std::pair{game::kLibraries[k].lo, game::kLibraries[k].hi};
        if (!same) problems.push_back("the library ranges derived from the regions and sections aren't game.hpp's kLibraries");
    }

    for (const game::RuntimeAddress& r : game::kRuntimeAddresses)
        if (auto it = anchors.found.find(r.pinned); it != anchors.found.end()) found.addresses.emplace_back(std::string(r.name), it->second);
    const Decoder decoder(xbe);
    for (const game::RuntimeData& ref : game::kRuntimeData) {
        const auto function = anchors.found.find(ref.function);
        if (function == anchors.found.end()) continue;  // the missing anchor is already reported
        const auto address = data_reference(xbe, decoder, function->second, ref);
        if (!address) {
            problems.push_back(std::format("couldn't resolve {} from the instruction at {:08X}+{:X}", ref.name, function->second, ref.offset));
        } else if (reference && *address != ref.pinned) {
            problems.push_back(std::format("{} resolves to {:08X}, expected {:08X}", ref.name, *address, ref.pinned));
        } else {
            found.addresses.emplace_back(ref.name, *address);
        }
    }
    for (const game::ExtraSymbol& s : game::kExtraSymbols)
        if (auto it = anchors.found.find(s.pinned); it != anchors.found.end())
            found.symbols.push_back({it->second, std::string(s.library), std::string(s.name)});

    const std::string title(selected.build ? selected.build->title : game::kTitle);
    if (!problems.empty()) {
        std::string why = pinned ? std::format("{}: the recorded facts don't hold for the pinned build:", title)
                                 : std::format("{} is a build this port has no complete description of; not found in it:", title);
        for (const std::string& p : problems) why += "\n  " + p;
        return std::unexpected(why);
    }
    if (!pinned) {
        std::string why = std::format(
            "{} is a build this port has no complete description of. Found by shape: {} XDK symbols, all {} anchors; .text's regions",
            title, found.symbols.size(), game::kAnchors.size());
        for (const TextRegion& r : found.text_regions) why += std::format(" {} {:08X}-{:08X}", r.name, r.lo, r.hi);
        why += ".\n  The runtime still has only the pinned build's addresses for these, so it can't run this build yet:";
        for (const game::PinnedOnly& p : game::kRuntimePinned) why += std::format("\n  {}: {}", p.where, list_addresses(p.addresses));
        return std::unexpected(why);
    }
    return found;
}

std::string build_tables_source(const FoundBuild& found, std::string_view build_name, std::string_view sha256) {
    std::string s = "// Generated by qilin lift: what it found in the build it lifted. Do not edit, do not commit.\n"
                    "#define QILIN_LIFTED_SCALAR 1\n#include \"guest.hpp\"\n\nnamespace qilin::gen {\n\n";
    s += "extern const XdkSymbolEntry kXdkSymbols[] = {\n";
    for (const XdkSymbolRow& r : found.symbols) s += std::format("    {{0x{:08X}u, \"{}\", \"{}\"}},\n", r.address, r.library, r.name);
    s += std::format("    {{0u, \"\", \"\"}}}};\nextern const size_t kXdkSymbolCount = {};\n\n", found.symbols.size());
    s += "extern const BuildAddress kBuildAddresses[] = {\n";
    for (const auto& [name, address] : found.addresses) s += std::format("    {{\"{}\", 0x{:08X}u}},\n", name, address);
    s += std::format("    {{\"\", 0u}}}};\nextern const size_t kBuildAddressCount = {};\n\n", found.addresses.size());
    s += "extern const BuildRegion kBuildRegions[] = {\n";
    for (const TextRegion& r : found.text_regions) s += std::format("    {{\"{}\", 0x{:08X}u, 0x{:08X}u}},\n", r.name, r.lo, r.hi);
    s += std::format("    {{\"\", 0u, 0u}}}};\nextern const size_t kBuildRegionCount = {};\n\n", found.text_regions.size());
    s += std::format("extern const char kBuildName[] = \"{}\";\n", build_name);
    s += std::format("extern const char kBuildSha256[] = \"{}\";\n\n}}  // namespace qilin::gen\n", sha256);
    return s;
}

std::expected<std::string, std::string> make_anchors(const Xbe& xbe, std::span<const uint8_t> file) {
    const std::vector<XdkSymbolRow> symbols = scan_xdk_symbols(file);
    std::string out = "// Generated by `qilin anchors` from the pinned (USA) build: {its address, the XDK symbol\n"
                      "// XbSymbolDatabase names there, or a byte pattern matching only there} (shape.hpp).\n";
    for (uint32_t a : game::anchored_addresses()) {
        const XdkSymbolRow* named = nullptr;
        for (const XdkSymbolRow& s : symbols)
            if (s.address == a && find_xdk_symbol(symbols, s.name) == &s) {
                named = &s;
                break;
            }
        if (named) {
            out += std::format("{{0x{:06X}, \"{}\", {{}}}},\n", a, named->name);
            continue;
        }
        auto pattern = make_pattern(xbe, a);
        if (!pattern) return std::unexpected(pattern.error());
        out += std::format("{{0x{:06X}, {{}}, \"{}\"}},\n", a, *pattern);
    }
    return out;
}

}  // namespace qilin
