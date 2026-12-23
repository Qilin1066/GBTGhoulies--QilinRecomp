#include "kept_files.hpp"

#include <mutex>
#include <streambuf>
#include <unordered_map>
#include <utility>

namespace qilin::host::kept_files {
namespace {

using Bytes = std::shared_ptr<const std::string>;
struct Kept {
    std::mutex lock;
    std::unordered_map<std::string, Bytes> files;
    uint64_t bytes = 0;
};
Kept& kept() {
    static Kept* const k = new Kept;  // never destroyed: the warm-up may outlast the statics
    return *k;
}

class MemoryBuffer : public std::streambuf {
public:
    explicit MemoryBuffer(Bytes bytes) : bytes_(std::move(bytes)) {
        char* const from = const_cast<char*>(bytes_->data());  // (only ever read: no put area)
        setg(from, from, from + bytes_->size());
    }

protected:
    pos_type seekoff(off_type by, std::ios_base::seekdir from, std::ios_base::openmode) override {
        const off_type base = from == std::ios_base::beg ? 0 : from == std::ios_base::end ? egptr() - eback() : gptr() - eback();
        return seekpos(pos_type(base + by), std::ios_base::in);
    }
    pos_type seekpos(pos_type to, std::ios_base::openmode) override {
        const off_type at = off_type(to);
        if (at < 0 || at > egptr() - eback()) return pos_type(off_type(-1));
        setg(eback(), eback() + at, egptr());
        return to;
    }

private:
    Bytes bytes_;
};

// An fstream, which kernel_io.cpp's handles hold.
class MemoryStream : public std::fstream {
public:
    explicit MemoryStream(Bytes bytes) : buffer_(std::move(bytes)) { std::ios::rdbuf(&buffer_); }

private:
    MemoryBuffer buffer_;
};

}  // namespace

void keep(const std::string& name, std::string bytes) {
    Kept& k = kept();
    const std::lock_guard<std::mutex> hold(k.lock);
    if (bytes.size() > kLargest || k.bytes + bytes.size() > kMost || k.files.contains(name)) return;
    k.bytes += bytes.size();
    k.files.emplace(name, std::make_shared<const std::string>(std::move(bytes)));
}

std::unique_ptr<std::fstream> open(const std::string& name, std::optional<uint64_t> size) {
    Bytes bytes;
    {
        Kept& k = kept();
        const std::lock_guard<std::mutex> hold(k.lock);
        const auto it = k.files.find(name);
        if (it == k.files.end() || (size && it->second->size() != *size)) return nullptr;
        bytes = it->second;
    }
    return std::make_unique<MemoryStream>(std::move(bytes));
}

std::unique_ptr<std::fstream> over(std::string bytes) { return std::make_unique<MemoryStream>(std::make_shared<const std::string>(std::move(bytes))); }

bool in_memory(const std::fstream& file) { return dynamic_cast<const MemoryStream*>(&file) != nullptr; }

void clear() {
    Kept& k = kept();
    const std::lock_guard<std::mutex> hold(k.lock);
    k.files.clear(), k.bytes = 0;
}

uint64_t bytes_kept() {
    Kept& k = kept();
    const std::lock_guard<std::mutex> hold(k.lock);
    return k.bytes;
}

}  // namespace qilin::host::kept_files
