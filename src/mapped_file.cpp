#include "itch/mapped_file.h"

#include <cerrno>
#include <cstring>

#include <fcntl.h>     // open
#include <sys/mman.h>  // mmap, munmap, madvise
#include <sys/stat.h>  // fstat
#include <unistd.h>    // close

namespace itch {

MappedFile::~MappedFile() { close(); }

bool MappedFile::open(const char* path, std::string& error) {
    close();  // allow re-opening the same object

    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        error = std::string("open: ") + std::strerror(errno);
        return false;
    }

    struct stat st;
    if (::fstat(fd, &st) != 0) {
        error = std::string("fstat: ") + std::strerror(errno);
        ::close(fd);
        return false;
    }
    const std::size_t size = static_cast<std::size_t>(st.st_size);

    // mmap of length 0 is an error, but an empty file is valid: nothing to parse.
    if (size == 0) {
        ::close(fd);
        return true;
    }

    // PROT_READ:   we never write, so a stray write segfaults instead of corrupting.
    // MAP_PRIVATE: our view is not shared with other processes (doesn't matter for
    //              read-only, but it's the conventional choice).
    void* addr = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);

    // The mapping keeps its own reference to the file, so the descriptor is no
    // longer needed whether or not mmap succeeded.
    ::close(fd);

    if (addr == MAP_FAILED) {
        error = std::string("mmap: ") + std::strerror(errno);
        return false;
    }

    // Hint: we'll read front to back once. The kernel then reads ahead
    // aggressively and can drop pages behind us. Only a hint, so ignore failure.
    ::madvise(addr, size, MADV_SEQUENTIAL);

    data_ = static_cast<const std::uint8_t*>(addr);
    size_ = size;
    return true;
}

void MappedFile::close() noexcept {
    if (data_ != nullptr) {
        // munmap takes a non-const void*; the cast only removes our const view.
        ::munmap(const_cast<std::uint8_t*>(data_), size_);
    }
    data_ = nullptr;
    size_ = 0;
}

}  // namespace itch
