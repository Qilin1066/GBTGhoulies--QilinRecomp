#include "file_io.hpp"

#include <cstdio>
#include <limits>
#include <sstream>
#include <streambuf>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
}
struct FlushFailure : std::stringbuf {
    int sync() override { return -1; }
};
struct CountingReads : std::stringbuf {
    using std::stringbuf::stringbuf;
    unsigned reads = 0;
    std::streamsize xsgetn(char* data, std::streamsize count) override {
        ++reads;
        return std::stringbuf::xsgetn(data, count);
    }
};
}  // namespace

int main() {
    namespace io = qilin::host::file_io;
    const auto delete_only = io::write_access(0x10000);
    const auto append_only = io::write_access(0x4);
    const auto full_write = io::write_access(0x6);
    check(delete_only == io::WriteAccess::None && !(io::open_mode(delete_only) & std::ios::out),
          "delete permission alone does not open the stream for data writes");
    check(append_only == io::WriteAccess::AppendOnly && (io::open_mode(append_only) & std::ios::out),
          "append-only permission opens the stream for writes");
    check(full_write == io::WriteAccess::Positional && io::write_offset(full_write, 1) == 1,
          "positional write permission takes precedence over append permission");
    std::stringstream journal("old", std::ios::in | std::ios::out | std::ios::binary);
    uint64_t journal_offset = io::write_offset(append_only, 0);
    check(io::write(journal, journal_offset, "new", 3) && journal_offset == 3 && journal.str() == "oldnew",
          "an append-only write at offset zero preserves existing bytes");

    std::stringstream file("old", std::ios::in | std::ios::out | std::ios::binary);
    uint64_t offset = std::numeric_limits<uint64_t>::max();
    check(io::write(file, offset, "new", 3), "append succeeds");
    check(offset == 3 && file.str() == "oldnew", "append resolves the end of file");
    offset = 1;
    check(io::write(file, offset, "X", 1) && file.str() == "oXdnew", "explicit offset still works");
    offset = std::numeric_limits<uint64_t>::max() - 2;
    check(!io::write(file, offset, "bad", 3) && file.str() == "oXdnew", "invalid offset does not write");
    check(io::flush(file), "ordinary flush succeeds");
    std::istringstream empty_file;
    check(io::stream_size(empty_file) == 0, "empty streams report a successful zero length");
    check(io::stream_size(file) == 6, "measures the open stream");
    file.seekg(0);
    char bytes[16]{};
    file.read(bytes, sizeof bytes);
    check(file.eof() && io::stream_size(file) == 6, "size query works after EOF");
    file.seekg(0);
    file.read(bytes, sizeof bytes);
    check(file.eof() && io::flush(file), "read EOF does not turn into a flush failure");
    FlushFailure buffer;
    std::iostream broken(&buffer);
    check(!io::flush(broken), "flush failure reaches the caller");
    broken.clear();
    offset = 0;
    check(!io::write(broken, offset, "save", 4), "write is unsuccessful if its flush fails");
    offset = io::kAppendOffset;
    check(!io::write(broken, offset, "save", 4) && offset == io::kAppendOffset,
          "an unsuccessful append does not resolve the caller's requested offset");
    offset = 0;
    check(!io::write(file, offset, nullptr, 1) && file.str() == "oXdnew",
          "a nonempty write requires a buffer");
    check(io::write(file, offset, nullptr, 0) && file.str() == "oXdnew",
          "an empty write never reads a buffer");

    // A header for a second voice must not evict the first voice's payload.
    std::string archive(0x18000, '\0');
    for (size_t i = 0; i < archive.size(); ++i) archive[i] = char((i / 3 + i / 4096) & 0xFF);
    CountingReads disc(archive, std::ios::in | std::ios::binary);
    std::istream stream(&disc);
    constexpr uint64_t first = 0x100, second = 0x9000;
    io::ArchiveReadAhead read_ahead;
    uint64_t stream_position = 0;
    char header[4]{};
    check(read_ahead.read(stream, stream_position, first, archive.size(), header, sizeof header) == sizeof header &&
          std::memcmp(header, archive.data() + first, sizeof header) == 0, "prime the first archive window");
    check(read_ahead.read(stream, stream_position, second, archive.size(), header, sizeof header) == sizeof header &&
          std::memcmp(header, archive.data() + second, sizeof header) == 0, "prime the second archive window");
    std::vector<char> payload(20472);
    for (const uint64_t start : {first + 8, second + 8}) {
        check(read_ahead.read(stream, stream_position, start, archive.size(), payload.data(), uint32_t(payload.size())) == payload.size() &&
              std::memcmp(payload.data(), archive.data() + start, payload.size()) == 0, "read an interleaved payload from its window");
    }
    check(disc.reads == 2 && stream_position == second + 0x8000, "two header reads cover both payloads without moving the stream");

    constexpr uint64_t gap_start = first + 0x7F00;
    check(read_ahead.read(stream, stream_position, gap_start, archive.size(), payload.data(), uint32_t(payload.size())) == 0x100 &&
          std::memcmp(payload.data(), archive.data() + gap_start, 0x100) == 0 && disc.reads == 2,
          "return only the contiguous prefix when there is a gap between windows");

    // Populate the higher window first so the lower read can leave two
    // overlapping windows. The request begins below both windows' overlap.
    constexpr uint64_t lower = 0x5000, overlap_start = second - 0x100;
    io::ArchiveReadAhead overlapping;
    check(overlapping.read(stream, stream_position, second, archive.size(), header, sizeof header) == sizeof header &&
          overlapping.read(stream, stream_position, lower, archive.size(), header, sizeof header) == sizeof header,
          "prime overlapping archive windows");
    check(overlapping.read(stream, stream_position, overlap_start, archive.size(), payload.data(), uint32_t(payload.size())) == payload.size() &&
          std::memcmp(payload.data(), archive.data() + overlap_start, payload.size()) == 0,
          "read a payload across both overlapping windows");
    check(disc.reads == 4 && stream_position == lower + 0x8000, "crossing overlapping windows requires no disk read");
    check(overlapping.read(stream, stream_position, lower, lower + 2, header, sizeof header) == 2,
          "a cached read obeys the current logical end of file");
    check(overlapping.read(stream, stream_position, lower, archive.size(), nullptr, sizeof header) == 0,
          "a nonempty cache read needs a buffer");
    uint64_t unknown = stream_position;
    std::istream unseekable(nullptr);
    check(overlapping.read(unseekable, unknown, 1, archive.size(), header, sizeof header) == 0 && unknown == io::kAppendOffset,
          "a failed seek does not advertise the requested cursor");
    check(overlapping.read(stream, stream_position, second, archive.size(), header, sizeof header) == sizeof header && disc.reads == 4,
          "a failed seek does not discard an unrelated cached window");
    return failures ? 1 : 0;
}
