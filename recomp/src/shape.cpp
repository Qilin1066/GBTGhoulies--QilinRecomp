#include "shape.hpp"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <format>

namespace qilin {

namespace {

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool matches_at(std::span<const uint8_t> image, size_t off, const BytePattern& p) {
    if (off + p.bytes.size() > image.size()) return false;
    for (size_t k = 0; k < p.bytes.size(); ++k)
        if (p.fixed[k] && image[off + k] != p.bytes[k]) return false;
    return true;
}

// Matches inside the code sections' file-backed bytes, the pattern wholly in one.
std::vector<uint32_t> find_in_code(const Xbe& xbe, const BytePattern& p, size_t limit) {
    std::vector<uint32_t> out;
    const auto image = xbe.image();
    if (p.bytes.empty()) return out;
    // The first fixed byte, searched for with std::find.
    size_t lead = 0;
    while (lead < p.bytes.size() && !p.fixed[lead]) ++lead;
    for (const XbeSection& s : xbe.sections) {
        if (!s.code || s.file_end() <= s.va) continue;
        const size_t lo = s.va - xbe.base, hi = std::min<size_t>(s.file_end() - xbe.base, image.size());
        if (hi - lo < p.bytes.size()) continue;
        const size_t last = hi - p.bytes.size();
        if (lead == p.bytes.size()) {
            for (size_t off = lo; off <= last; ++off) {
                out.push_back(uint32_t(xbe.base + off + p.offset));
                if (out.size() >= limit) return out;
            }
            continue;
        }
        for (size_t off = lo; off <= last;) {
            const auto it = std::find(image.begin() + off + lead, image.begin() + last + lead + 1, p.bytes[lead]);
            if (it == image.begin() + last + lead + 1) break;
            off = size_t(it - image.begin()) - lead;
            if (matches_at(image, off, p)) {
                out.push_back(uint32_t(xbe.base + off + p.offset));
                if (out.size() >= limit) return out;
            }
            ++off;
        }
    }
    return out;
}

}  // namespace

std::expected<BytePattern, std::string> BytePattern::parse(std::string_view text) {
    BytePattern p;
    const std::string original(text);
    std::string bytes(text);
    if (const size_t bar = bytes.find('|'); bar != std::string::npos) {
        if (bar % 2 || bytes.find('|', bar + 1) != std::string::npos)
            return std::unexpected(std::format("pattern \"{}\" has a misplaced |", original));
        bytes.erase(bar, 1);
        p.offset = bar / 2;
    }
    text = bytes;
    if (text.empty() || text.size() % 2) return std::unexpected(std::format("pattern \"{}\" isn't whole bytes", original));
    for (size_t k = 0; k < text.size(); k += 2) {
        if (text[k] == '?' && text[k + 1] == '?') {
            p.bytes.push_back(0);
            p.fixed.push_back(false);
            continue;
        }
        const int hi = hex_digit(text[k]), lo = hex_digit(text[k + 1]);
        if (hi < 0 || lo < 0) return std::unexpected(std::format("pattern \"{}\" has a byte that isn't hex or ??", original));
        p.bytes.push_back(uint8_t(hi * 16 + lo));
        p.fixed.push_back(true);
    }
    return p;
}

std::string pattern_text(const BytePattern& p) {
    std::string text;
    for (size_t k = 0; k < p.bytes.size(); ++k) {
        if (p.offset && k == p.offset) text += '|';
        text += p.fixed[k] ? std::format("{:02X}", p.bytes[k]) : "??";
    }
    // An address just past every byte (only a lead matched: the code at it
    // didn't decode) keeps its "|": without it the pattern named the lead's
    // first byte instead.
    if (p.offset && p.offset == p.bytes.size()) text += '|';
    return text;
}

std::vector<uint32_t> find_pattern(const Xbe& xbe, const BytePattern& pattern, size_t limit) {
    return find_in_code(xbe, pattern, limit);
}

namespace {

// The instructions from `from` up to `to` (exactly: an instruction may not
// run past it), masked: calls' and jumps' 32-bit displacements, and
// displacements and immediates that are addresses inside the image, since
// those differ between builds. False if the bytes don't decode so.
bool append_masked(const Xbe& xbe, const XbeSection& section, uint32_t from, uint32_t to, BytePattern& p, size_t& fixed) {
    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LEGACY_32, ZYDIS_STACK_WIDTH_32);
    const auto image = xbe.image();
    const auto in_image = [&](uint64_t v) { return v >= xbe.base && v < xbe.image_end(); };
    for (uint32_t a = from; a < to;) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        const size_t off = a - xbe.base;
        if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, image.data() + off, section.file_end() - a, &ins, ops))) return false;
        if (a + ins.length > to) return false;
        std::vector<bool> keep(ins.length, true);
        auto mask = [&](uint8_t at, uint8_t bits) {
            for (uint8_t k = 0; k < bits / 8 && at + k < ins.length; ++k) keep[at + k] = false;
        };
        if (ins.raw.disp.size && in_image(uint32_t(ins.raw.disp.value))) mask(ins.raw.disp.offset, ins.raw.disp.size);
        for (const auto& imm : ins.raw.imm) {
            if (!imm.size) continue;
            if ((imm.is_relative && imm.size == 32) || (!imm.is_relative && in_image(uint32_t(imm.value.u))))
                mask(imm.offset, imm.size);
        }
        for (uint8_t k = 0; k < ins.length; ++k) {
            p.bytes.push_back(keep[k] ? image[off + k] : 0);
            p.fixed.push_back(keep[k]);
            fixed += keep[k];
        }
        a += ins.length;
    }
    return true;
}

// The end of the instruction at `a`, or 0 where the bytes don't decode.
uint32_t instruction_end(const Xbe& xbe, const XbeSection& section, uint32_t a) {
    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LEGACY_32, ZYDIS_STACK_WIDTH_32);
    ZydisDecodedInstruction ins;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    if (a >= section.file_end()) return 0;
    if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, xbe.image().data() + (a - xbe.base), section.file_end() - a, &ins, ops))) return 0;
    return a + ins.length;
}

}  // namespace

std::expected<std::string, std::string> make_pattern(const Xbe& xbe, uint32_t address) {
    constexpr size_t kMaxBytes = 128, kMinFixed = 8, kMaxLead = 32;
    const XbeSection* section = xbe.code_section_at(address);
    if (!section) return std::unexpected(std::format("{:08X} isn't in a code section", address));
    // The code from the address on, an instruction at a time, until it
    // matches only there.
    BytePattern p;
    size_t fixed = 0;
    for (uint32_t a = address; p.bytes.size() < kMaxBytes;) {
        const uint32_t next = instruction_end(xbe, *section, a);
        if (!next) {
            if (a >= section->file_end()) break;
            return std::unexpected(std::format("{:08X}: the bytes at {:08X} aren't an instruction", address, a));
        }
        if (!append_masked(xbe, *section, a, next, p, fixed)) break;
        a = next;
        if (fixed < kMinFixed) continue;
        const auto where = find_in_code(xbe, p, 2);
        if (where.size() == 1 && where[0] == address) return pattern_text(p);
    }
    // Code that repeats (a run of alike static initializers): the
    // instructions leading up to the address too, from the nearest start
    // back that decodes into instructions ending exactly at it.
    for (uint32_t back = 1; back <= kMaxLead && address - back >= section->va; ++back) {
        BytePattern lead;
        size_t lead_fixed = 0;
        if (!append_masked(xbe, *section, address - back, address, lead, lead_fixed)) continue;
        lead.offset = lead.bytes.size();
        lead.bytes.insert(lead.bytes.end(), p.bytes.begin(), p.bytes.end());
        lead.fixed.insert(lead.fixed.end(), p.fixed.begin(), p.fixed.end());
        const auto where = find_in_code(xbe, lead, 2);
        if (where.size() == 1 && where[0] == address) return pattern_text(lead);
    }
    return std::unexpected(std::format("{:08X}: no pattern of up to {} bytes, nor {} bytes before it, matches only there", address, kMaxBytes, kMaxLead));
}

AnchorResult resolve_anchors(const Xbe& xbe, std::span<const XdkSymbolRow> symbols, std::span<const Anchor> anchors, bool pinned) {
    AnchorResult r;
    for (const Anchor& anchor : anchors) {
        std::vector<uint32_t> where;
        std::string how;
        if (!anchor.symbol.empty()) {
            how = std::format("the XDK symbol {}", anchor.symbol);
            if (const XdkSymbolRow* s = find_xdk_symbol(symbols, anchor.symbol)) where.push_back(s->address);
        } else {
            how = "its byte pattern";
            const auto p = BytePattern::parse(anchor.pattern);
            if (!p) {
                r.problems.push_back(std::format("{:08X}: {}", anchor.pinned, p.error()));
                continue;
            }
            where = find_in_code(xbe, *p, 2);
        }
        if (where.empty()) {
            r.problems.push_back(std::format("{:08X} (pinned build's): {} isn't found", anchor.pinned, how));
        } else if (where.size() > 1) {
            r.problems.push_back(std::format("{:08X} (pinned build's): {} matches more than once ({:08X}, {:08X})", anchor.pinned, how, where[0], where[1]));
        } else if (pinned && where[0] != anchor.pinned) {
            r.problems.push_back(std::format("{:08X}: {} is at {:08X} in the pinned build", anchor.pinned, how, where[0]));
        } else {
            r.found[anchor.pinned] = where[0];
        }
    }
    return r;
}

}  // namespace qilin
