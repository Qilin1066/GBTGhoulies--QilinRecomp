#include "capture_archive.hpp"

#include <cstdlib>
#include <stdexcept>

int main() {
    using namespace qilin::gfx::capture;
    namespace fs = std::filesystem;
    const auto work = fs::temp_directory_path() /
        ("qilin-xbox-capture-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(work)) return 1;
    const auto first = reserve_folder(work), second = reserve_folder(work);
    if (first.empty() || second.empty() || first == second) return 2;
    const auto trace = first / "trace.txt";
    std::ofstream(trace) << "original";
    const auto reserved = archive_for(first);
    std::ofstream(reserved) << "old archive";
    std::string why;
    if (pack_flat_capture(first, &why) || why.empty() || !fs::is_regular_file(trace) || fs::file_size(reserved) != 11) return 3;
    fs::remove(reserved);
    const auto invalid = first / std::string(100, 'x');
    std::ofstream(invalid) << "unrepresentable name";
    if (pack_flat_capture(first) || fs::exists(reserved) || !fs::is_regular_file(trace) || !fs::is_regular_file(invalid)) return 4;
    fs::remove(invalid);
    fs::create_directory(first / "subdirectory");
    if (pack_flat_capture(first) || fs::exists(reserved) || !fs::is_regular_file(trace) || !fs::is_directory(first / "subdirectory")) return 5;
    fs::remove(first / "subdirectory");
    if (!pack_flat_capture(first) || fs::exists(first) || fs::file_size(reserved) != 2048) return 6;
    const auto third = reserve_folder(work);
    if (third.empty() || third == first || third == second) return 7;
    std::ofstream(second / "z.txt") << "last";
    std::ofstream(second / "a.txt") << "first";
    if (!pack_flat_capture(second)) return 8;
    {
        std::ifstream packed(archive_for(second), std::ios::binary);
        char name[5]{};
        if (!packed.read(name, sizeof name) || std::string_view(name, sizeof name) != "a.txt") return 9;
        if (!packed.seekg(1024) || !packed.read(name, sizeof name) || std::string_view(name, sizeof name) != "z.txt") return 10;
        // Dated now, not 1970: the header's mtime (octal seconds) is after 2020.
        char mtime[12]{};
        if (!packed.seekg(1024 + 136) || !packed.read(mtime, 11) || std::strtoull(mtime, nullptr, 8) < 1577836800ull) return 14;
    }
    fs::remove(archive_for(second));
    fs::remove(reserved);
    fs::remove(third);
    const auto unpublished = work / "not-published.tar";
    bool premature = false;
    if (qilin::platform::atomic_create(unpublished, [&](std::FILE* file) {
        premature = fs::exists(unpublished);
        std::fputs("partial", file);
        return false;
    }) || premature || fs::exists(unpublished) || !fs::is_empty(work)) return 11;
    try {
        qilin::platform::atomic_create(unpublished, [](std::FILE* file) -> bool {
            std::fputs("partial", file);
            throw std::runtime_error("fixture");
        });
        return 12;
    } catch (const std::runtime_error&) {
        if (fs::exists(unpublished) || !fs::is_empty(work)) return 13;
    }
    fs::remove(work);
    return 0;
}
