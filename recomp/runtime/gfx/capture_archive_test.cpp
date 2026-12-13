#include "capture_archive.hpp"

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
    if (pack_flat_capture(first) || !fs::is_regular_file(trace) || fs::file_size(reserved) != 11) return 3;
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
    fs::remove(reserved);
    fs::remove(second);
    fs::remove(third);
    fs::remove(work);
    return 0;
}
