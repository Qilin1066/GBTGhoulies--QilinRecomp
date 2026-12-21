// The XDK library functions and variables in an XBE, found by signature with
// XbSymbolDatabase (third_party/xbsymboldatabase, MIT) when `qilin lift`
// runs, for whichever build it is given: the table the runtime names and
// replaces library code by (written into the lift's output, gen/build.cpp),
// and the anchors the build's other facts are found from (anchors.inc,
// shape.hpp). The same rows tools/gen/xdk_symbols.py made from the
// database's command-line tool, in the same order.
#pragma once

#include <compare>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace qilin {

struct XdkSymbolRow {
    uint32_t address;
    std::string library;  // as the database names it, at most 8 characters ("D3D8", "XAPILIB")
    std::string name;
    auto operator<=>(const XdkSymbolRow&) const = default;
};

// Every symbol the database finds in the XBE file's bytes, sorted by address,
// then library and name. Left out, as the generator did: the "_OFFSET"
// symbols and values below the image base, which are offsets, not addresses.
std::vector<XdkSymbolRow> scan_xdk_symbols(std::span<const uint8_t> xbe_file);

// The rows as C++ initialisers, one a line: {0x0014AD66, "XAPILIB", "XLaunchNewImageA"},
std::string xdk_symbol_lines(std::span<const XdkSymbolRow> rows);

// The first row of that name, or null.
const XdkSymbolRow* find_xdk_symbol(std::span<const XdkSymbolRow> rows, std::string_view name);

}  // namespace qilin
