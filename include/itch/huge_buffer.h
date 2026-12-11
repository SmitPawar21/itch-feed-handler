#pragma once

// HugeBuffer<T>: a fixed-size array of T in anonymous memory that asks the kernel
// for 2 MB transparent huge pages (THP) instead of 4 KB pages.
//
// Why: the order table and the price-level windows are hundreds of MB, touched at
// random. With 4 KB pages almost every access also misses the TLB (the CPU's cache
// of virtual->physical translations) and pays a page-table walk. One 2 MB page
// covers 512x more memory per TLB entry. See results/optimizations.md.
//
// How:
//  - mmap(MAP_ANONYMOUS) returns zero-filled memory, committed lazily page by
//    page on first touch. T must therefore be valid when all its bytes are zero.
//  - THP is only used for 2 MB-aligned 2 MB ranges, and mmap only promises 4 KB
//    alignment, so we map 2 MB extra and start the array at the next 2 MB boundary.
//  - madvise(MADV_HUGEPAGE) opts this range in (the system setting here is
//    "madvise": only ranges that ask get huge pages). It is a hint: if the kernel
//    can't find a free 2 MB block it silently falls back to 4 KB pages, so the
//    program is correct either way.
//
// Startup-only: the constructor throws std::bad_alloc if mmap fails. Nothing on
// the hot path allocates.

#include <sys/mman.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

namespace itch {

inline constexpr std::size_t kHugePageSize = std::size_t{2} << 20;  // 2 MB

template <typename T>
class HugeBuffer {
    static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>,
                  "memory comes from mmap: no constructors or destructors are run");

public:
    HugeBuffer() = default;

    explicit HugeBuffer(std::size_t count) : size_(count) {
        if (count == 0) return;
        map_bytes_ = count * sizeof(T) + kHugePageSize;  // + slack for alignment
        void* p = mmap(nullptr, map_bytes_, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) throw std::bad_alloc();
        map_ = p;
        const auto addr = reinterpret_cast<std::uintptr_t>(p);
        const std::uintptr_t aligned = (addr + kHugePageSize - 1) & ~(kHugePageSize - 1);
        data_ = reinterpret_cast<T*>(aligned);
        madvise(data_, count * sizeof(T), MADV_HUGEPAGE);  // hint; failure is harmless
    }

    ~HugeBuffer() {
        if (map_ != nullptr) munmap(map_, map_bytes_);
    }

    // Owns a mapping: movable, not copyable.
    HugeBuffer(HugeBuffer&& other) noexcept { swap(other); }
    HugeBuffer& operator=(HugeBuffer&& other) noexcept {
        HugeBuffer(std::move(other)).swap(*this);
        return *this;
    }
    HugeBuffer(const HugeBuffer&) = delete;
    HugeBuffer& operator=(const HugeBuffer&) = delete;

    // Touch every page now so the page faults (and the kernel zeroing them)
    // happen at startup instead of inside the measured loop. Writing zeros keeps
    // the "all bytes zero" contents.
    void prefault() noexcept {
        if (size_ != 0) std::memset(static_cast<void*>(data_), 0, size_ * sizeof(T));
    }

    // Exchanges pointers only: no allocation, no copying (used by OrderTable::rebuild).
    void swap(HugeBuffer& other) noexcept {
        std::swap(map_, other.map_);
        std::swap(map_bytes_, other.map_bytes_);
        std::swap(data_, other.data_);
        std::swap(size_, other.size_);
    }

    T& operator[](std::size_t i) noexcept { return data_[i]; }
    const T& operator[](std::size_t i) const noexcept { return data_[i]; }
    T* begin() noexcept { return data_; }
    T* end() noexcept { return data_ + size_; }
    const T* begin() const noexcept { return data_; }
    const T* end() const noexcept { return data_ + size_; }
    T* data() noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }

private:
    void* map_ = nullptr;       // what mmap returned (passed back to munmap)
    std::size_t map_bytes_ = 0;
    T* data_ = nullptr;         // first 2 MB boundary inside the mapping
    std::size_t size_ = 0;
};

}  // namespace itch
