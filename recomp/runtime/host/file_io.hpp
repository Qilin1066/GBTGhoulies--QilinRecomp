#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <vector>

namespace qilin::host::file_io {

enum class WriteAccess { None, AppendOnly, Positional };

inline WriteAccess write_access(uint32_t granted_access) {
    if (granted_access & 0x2) return WriteAccess::Positional;  // FILE_WRITE_DATA
    if (granted_access & 0x4) return WriteAccess::AppendOnly;  // FILE_APPEND_DATA
    return WriteAccess::None;
}

inline std::ios::openmode open_mode(WriteAccess access) {
    auto mode = std::ios::binary | std::ios::in;
    if (access != WriteAccess::None) mode |= std::ios::out;
    return mode;
}

// Measures the already open stream and leaves its underlying cursor
// unspecified. The caller can then seek while retaining its guest cursor.
inline std::optional<uint64_t> stream_size(std::istream& stream) {
    stream.clear();
    stream.seekg(0, std::ios::end);
    const auto end = stream.tellg();
    stream.clear();
    if (end < 0) return std::nullopt;
    return static_cast<uint64_t>(end);
}

constexpr uint64_t kAppendOffset = std::numeric_limits<uint64_t>::max();

inline uint64_t write_offset(WriteAccess access, uint64_t requested) {
    return access == WriteAccess::AppendOnly ? kAppendOffset : requested;
}

inline bool flush(std::ostream& stream) {
    // A preceding read may have reached EOF; that is not a flush failure.
    if (stream.eof() && !stream.bad()) stream.clear();
    stream.flush();
    return bool(stream);
}

// NtWriteFile's all-ones offset means append. Return the resolved offset
// so the caller advances its file position from the actual end of file.
inline bool write(std::iostream& stream, uint64_t& offset, const char* bytes, uint32_t length) {
    if (length && !bytes) return false;
    stream.clear();
    uint64_t target = offset;
    if (target == kAppendOffset) {
        stream.seekp(0, std::ios::end);
        const std::streamoff end = stream.tellp();
        if (end < 0 || !stream) return false;
        target = static_cast<uint64_t>(end);
    }
    if (target > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max()) - length) return false;
    if (!stream.seekp(static_cast<std::streamoff>(target))) return false;
    if (length) stream.write(bytes, length);
    if (!flush(stream)) return false;
    offset = target;
    return true;
}

// Tiny reads of a read-only file (a header, then a seek past its metadata to
// the payload, as an archive's streams read): the first read of at most 8
// bytes fills a 32 KB window, and the reads after it are served from there.
// A second window keeps another stream's header on the same file.
class ArchiveReadAhead {
public:
    uint32_t read(std::istream& stream, uint64_t& stream_position, uint64_t offset, uint64_t size,
                  char* output, uint32_t length) {
        if (!output || !length || offset >= size || offset > uint64_t(std::numeric_limits<std::streamoff>::max())) return 0;
        length = uint32_t(std::min<uint64_t>(length, size - offset));

        const unsigned older = recent_ ^ 1;
        const uint32_t recent_bytes = windows_[recent_].available(offset, length);
        const uint32_t older_bytes = windows_[older].available(offset, length);
        if (recent_bytes || older_bytes) {
            if (older_bytes > recent_bytes) recent_ = older;
            const uint32_t prefix = windows_[recent_].copy(offset, output, length);
            if (prefix == length) return prefix;
            // The other window may continue this payload. The caller reads
            // from disk only after the contiguous cached bytes end.
            const unsigned next = recent_ ^ 1;
            const uint32_t suffix = windows_[next].copy(offset + prefix, output + prefix, length - prefix);
            if (suffix) recent_ = next;
            return prefix + suffix;
        }
        if (length > 8) return 0;

        if (stream_position != offset || !stream.good()) {
            stream.clear();
            stream.seekg(std::streamoff(offset));
            if (!stream) {
                stream_position = kAppendOffset;  // the underlying cursor is unknown
                return 0;
            }
        }
        constexpr size_t window_bytes = 32 * 1024;
        Window& window = windows_[older];
        window.data.resize(window_bytes);
        window.offset = offset;
        stream.read(window.data.data(), std::streamsize(std::min<uint64_t>(size - offset, window_bytes)));
        window.bytes = size_t(stream.gcount());
        if (stream.bad() || (stream.fail() && !stream.eof())) {
            stream_position = kAppendOffset;
            window.bytes = 0;
        } else {
            stream_position = offset + window.bytes;
        }
        if (!window.bytes) return 0;
        recent_ = older;
        return window.copy(offset, output, length);
    }

private:
    struct Window {
        std::vector<char> data;
        uint64_t offset = 0;
        size_t bytes = 0;

        uint32_t available(uint64_t start, uint32_t length) const {
            if (start < offset || start - offset >= bytes) return 0;
            return uint32_t(std::min<uint64_t>(length, bytes - (start - offset)));
        }

        uint32_t copy(uint64_t start, char* output, uint32_t length) const {
            const uint32_t copied = available(start, length);
            if (copied) std::memcpy(output, data.data() + size_t(start - offset), copied);
            return copied;
        }
    };
    std::array<Window, 2> windows_;
    unsigned recent_ = 0;
};

}  // namespace qilin::host::file_io
