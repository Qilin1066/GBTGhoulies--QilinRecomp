// Finding a build's code by its shape: byte patterns over the XBE's code
// sections, and anchors, each one fact the project records for its pinned
// build (an address) with how to find it in another build: by the XDK
// symbol the scan names (xdk_scan.hpp) or by a byte pattern.
//
// A pattern is hex, two digits a byte, with "??" for a byte that may differ
// between builds ("8B44240485C0E8????????"): `qilin anchors` makes them from
// the pinned build, masking each call's and jump's 32-bit displacement and
// every operand that holds an address inside the image, and lengthening the
// pattern until it matches only there.
//
// For the pinned build every anchor must find exactly its recorded address
// (the check that the patterns and symbols are right); for an unchecked one
// what is found is used, and what isn't is named.
#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "xbe.hpp"
#include "xdk_scan.hpp"

namespace qilin {

struct BytePattern {
    std::vector<uint8_t> bytes;
    std::vector<bool> fixed;  // false: "??"
    size_t offset = 0;        // where the address is in it: after a "|" (the bytes before it lead up to the address)
    static std::expected<BytePattern, std::string> parse(std::string_view text);
};

// The pattern as parse() reads it: hex bytes, "??", and the "|" before the address.
std::string pattern_text(const BytePattern& p);

// Where the pattern matches in the XBE's code sections (their file-backed
// bytes), at most `limit` matches.
std::vector<uint32_t> find_pattern(const Xbe& xbe, const BytePattern& pattern, size_t limit = 2);

// A pattern that matches the code at `address` and nowhere else, or why none
// does (the bytes don't decode, or no pattern up to 128 bytes is unique).
std::expected<std::string, std::string> make_pattern(const Xbe& xbe, uint32_t address);

struct Anchor {
    uint32_t pinned;           // the pinned build's address: the key the project's lists use
    std::string_view symbol;   // the XDK symbol at it, or empty
    std::string_view pattern;  // or the bytes there
};

struct AnchorResult {
    std::map<uint32_t, uint32_t> found;  // pinned address -> this build's
    std::vector<std::string> problems;   // what wasn't found, or found elsewhere than pinned
};

// Each anchor in this build. `pinned`: this is the pinned build, so each
// must be found at exactly its recorded address.
AnchorResult resolve_anchors(const Xbe& xbe, std::span<const XdkSymbolRow> symbols, std::span<const Anchor> anchors, bool pinned);

}  // namespace qilin
