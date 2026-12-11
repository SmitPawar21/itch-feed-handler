#pragma once
// Read-only memory-mapped file (Linux / POSIX).
//
// mmap makes the file's bytes appear directly in our address space: the kernel
// loads 4 KiB pages on first touch (a "page fault") straight from its page cache.
// Compared with read() into a buffer there is no extra copy and no buffer
// management, and the parser can take a plain (pointer, length) over the whole
// file. That's what "zero-copy" means here.

#include <cstddef>
#include <cstdint>
#include <string>

namespace itch {

class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile();

    // Owns a mapping: copying would unmap twice, so forbid it.
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    // Maps `path` read-only. On failure returns false and sets `error`.
    // Startup code, not hot path, so std::string is fine here.
    bool open(const char* path, std::string& error);

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }

private:
    void close() noexcept;

    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

}  // namespace itch
