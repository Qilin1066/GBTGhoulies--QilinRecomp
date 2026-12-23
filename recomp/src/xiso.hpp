// Reader for an original Xbox disc image (the Xbox DVD file system, "XISO"),
// so the tools can take the owner's dump as it is: `qilin disc`, `qilin
// extract`, and default.xbe read straight out of the image.
//
// Written from the format's public description: a volume descriptor in
// sector 32 of the game partition (20-byte magic at its start and end, the
// root directory's sector and size after the first), and directories stored
// as binary trees of entries on four-byte boundaries. The game partition
// starts at byte 0 of an image made of the game partition alone, or at a
// fixed offset in a full-disc dump; both are tried.
//
// Everything is validated: a table or file that runs outside the image, a
// tree with a loop or an entry past its directory is an error with the
// place named, never a short read.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <span>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace qilin {

struct XisoFile {
    std::string path;      // from the root, '/' between names, as stored (no leading '/')
    uint64_t offset = 0;   // byte offset in the image
    uint32_t size = 0;
    bool directory = false;
};

struct XisoExtraction {
    std::size_t files = 0;
    uint64_t bytes = 0;
};

class Xiso {
public:
    // Reads `out.size()` bytes at `offset`; false if they aren't all there.
    using ReadFn = std::function<bool(uint64_t offset, std::span<uint8_t> out)>;

    // Recognizes an Xbox volume without reading its directory tree.
    static bool has_volume_descriptor(const std::filesystem::path& path);
    // What a file that isn't such an image is, where its first bytes or its
    // name say, with what to do about it ("a zip archive, not ..."); else empty.
    static std::string other_kind(const std::filesystem::path& path);
    // File-backed reads can run concurrently, including through copies of the Xiso.
    // An image split to fit a disk with a file size limit (NAME.1.iso,
    // NAME.2.iso ...) is opened by its first part, the others beside it.
    static std::expected<Xiso, std::string> open(const std::string& path);
    // A supplied reader is responsible for its own synchronization.
    static std::expected<Xiso, std::string> open(ReadFn read, uint64_t size);

    uint64_t partition_offset() const { return partition_; }
    // Every file and directory, directories before their contents, each
    // directory's entries in name order (the tree's own order).
    const std::vector<XisoFile>& files() const { return files_; }
    // By path, ignoring ASCII case as the Xbox does. nullptr if absent.
    const XisoFile* find(std::string_view path) const;
    std::expected<std::vector<uint8_t>, std::string> read(const XisoFile& f) const;
    // Bytes of the image itself, for a reader of parts of files.
    bool read_at(uint64_t offset, std::span<uint8_t> out) const { return read_ && read_(offset, out); }
    // Copies a file in chunks, using the caller's reusable buffer.
    std::expected<void, std::string> copy(const XisoFile& f, std::ostream& out, std::span<uint8_t> buffer) const;

    static constexpr uint32_t kSector = 2048;

private:
    std::expected<void, std::string> walk(uint32_t sector, uint32_t size, const std::string& prefix, int depth);

    ReadFn read_;
    uint64_t size_ = 0, partition_ = 0;
    std::vector<XisoFile> files_;
    std::set<uint64_t> active_directories_;
    size_t entry_count_ = 0;
};

// Extracts whole files below root; optional "only" matches a disc file or directory.
std::expected<XisoExtraction, std::string> extract_xiso(const Xiso& disc, const std::filesystem::path& image,
                                                       const std::filesystem::path& root, std::string_view only);

}  // namespace qilin
