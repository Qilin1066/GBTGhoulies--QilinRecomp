#include "xdk_scan.hpp"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <stdexcept>

// The library's header defines a table of names (xbe_type_str) this file has no use for.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#include "libXbSymbolDatabase.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace qilin {

namespace {

// The database reports each symbol through a callback without a context
// pointer: the scan in progress collects them here (scans aren't run on two
// threads at once).
std::vector<XdkSymbolRow>* g_rows = nullptr;

void on_symbol(const char* library, uint32_t, uint32_t, const char* symbol, xbaddr address, uint32_t, uint32_t, uint32_t, uint32_t,
               const XbSDBSymbolParam*) {
    // As the command-line tool printed them ("%.8s__%s = 0x%08x") and the
    // generator read them back.
    const std::string_view name(symbol);
    if (name.ends_with("_OFFSET") || address < 0x10000) return;
    // (A library's name is up to 8 characters, not always terminated.)
    size_t length = 0;
    while (length < 8 && library[length]) ++length;
    g_rows->push_back({address, std::string(library, length), std::string(name)});
}

void on_message(xb_output_message, const char*) {}

}  // namespace

std::vector<XdkSymbolRow> scan_xdk_symbols(std::span<const uint8_t> xbe_file) {
    if (xbe_file.size() < 0x200 || !std::equal(xbe_file.begin(), xbe_file.begin() + 4, "XBEH")) throw std::runtime_error("not an XBE");
    std::vector<XdkSymbolRow> rows;
    g_rows = &rows;
    XbSDB_SetOutputMessage(&on_message);
    const void* xbe = xbe_file.data();
    std::vector<XbSDBLibrary> libraries(XbSDB_GenerateLibraryFilter(xbe, nullptr));
    XbSDBLibraryHeader library_header{unsigned(libraries.size()), libraries.data()};
    XbSDB_GenerateLibraryFilter(xbe, &library_header);
    std::vector<XbSDBSection> sections(XbSDB_GenerateSectionFilter(xbe, nullptr, true));
    XbSDBSectionHeader section_header{unsigned(sections.size()), sections.data()};
    XbSDB_GenerateSectionFilter(xbe, &section_header, true);
    // An executable linking no XDK library the database knows (the tests'
    // synthetic ones), or with no code section, has none of its symbols.
    if (libraries.empty() || sections.empty()) {
        g_rows = nullptr;
        return rows;
    }
    XbSDBContextHandle context = nullptr;
    if (!XbSDB_CreateContext(&context, &on_symbol, library_header, section_header, XbSDB_GetKernelThunkAddress(xbe))) {
        g_rows = nullptr;
        throw std::runtime_error("XbSymbolDatabase couldn't start a scan of this XBE");
    }
    XbSDBContext_ScanManual(context);
    XbSDBContext_ScanAllLibraryFilter(context);
    XbSDBContext_RegisterXRefs(context);
    XbSDBContext_Release(context);
    g_rows = nullptr;
    std::ranges::sort(rows);
    return rows;
}

std::string xdk_symbol_lines(std::span<const XdkSymbolRow> rows) {
    std::string out;
    for (const XdkSymbolRow& r : rows) out += std::format("{{0x{:08X}, \"{}\", \"{}\"}},\n", r.address, r.library, r.name);
    return out;
}

const XdkSymbolRow* find_xdk_symbol(std::span<const XdkSymbolRow> rows, std::string_view name) {
    for (const XdkSymbolRow& r : rows)
        if (r.name == name) return &r;
    return nullptr;
}

}  // namespace qilin
