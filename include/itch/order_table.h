#pragma once
// Pre-allocated open-addressing hash map: order reference -> Order.
//
// Why not std::unordered_map? It allocates a node per insert (malloc in the hot
// path) and chases a pointer per lookup (cache miss). Here every entry lives
// inline in one flat array that is allocated once, in the constructor.
//
// Design:
//   - Capacity is a power of two, so "index mod capacity" is a cheap bit-mask.
//   - Linear probing: on a collision try the next slot, then the next... Neighbouring
//     slots share cache lines, so a probe sequence is usually one cache miss.
//   - Deletes leave a TOMBSTONE. We can't just mark the slot empty: lookups stop
//     at the first empty slot, so emptying a slot in the middle of another key's
//     probe chain would make that key unfindable.
//   - Tombstones are reused by inserts, but they still lengthen probe chains.
//     When live + tombstones exceeds 3/4 of capacity we rebuild into a second
//     pre-allocated array, which drops every tombstone. Amortised O(1), no malloc.

#include <cstddef>
#include <cstdint>

#include "itch/book_types.h"
#include "itch/huge_buffer.h"

namespace itch {

class OrderTable {
public:
    enum class InsertResult { Inserted, Duplicate, Full };

    // Holds up to `max_orders` live orders. Capacity is the smallest power of two
    // >= 2 * max_orders, so the table is at most half full of live entries.
    explicit OrderTable(std::size_t max_orders) {
        std::size_t capacity = 16;
        int bits = 4;
        while (capacity < 2 * max_orders) {
            capacity *= 2;
            ++bits;
        }
        mask_ = capacity - 1;
        shift_ = 64 - bits;
        max_live_ = capacity / 2;
        max_used_ = capacity / 4 * 3;
        // The only allocations this class ever makes. Zero bytes are an Empty
        // slot (ref 0, State::Empty == 0), so fresh mmap memory is a valid table.
        slots_ = HugeBuffer<Slot>(capacity);
        spare_ = HugeBuffer<Slot>(capacity);
        slots_.prefault();  // commit now, not on the hot path; spare_ only on rebuild
    }

    InsertResult insert(std::uint64_t ref, const Order& order) noexcept {
        if (size_ >= max_live_) return InsertResult::Full;
        if (size_ + tombstones_ >= max_used_) rebuild();

        std::size_t first_tombstone = kNone;
        for (std::size_t i = home_slot(ref);; i = (i + 1) & mask_) {
            Slot& slot = slots_[i];
            if (slot.state == State::Empty) {
                // Key is not present. Reuse the earliest tombstone on the path if any:
                // it keeps the probe chain short.
                std::size_t target = i;
                if (first_tombstone != kNone) {
                    target = first_tombstone;
                    --tombstones_;
                }
                slots_[target] = Slot{ref, order, State::Full};
                ++size_;
                return InsertResult::Inserted;
            }
            if (slot.state == State::Tombstone) {
                if (first_tombstone == kNone) first_tombstone = i;
            } else if (slot.ref == ref) {
                return InsertResult::Duplicate;
            }
        }
    }

    Order* find(std::uint64_t ref) noexcept {
        const std::size_t i = find_slot(ref);
        return i == kNone ? nullptr : &slots_[i].order;
    }

    const Order* find(std::uint64_t ref) const noexcept {
        const std::size_t i = find_slot(ref);
        return i == kNone ? nullptr : &slots_[i].order;
    }

    bool erase(std::uint64_t ref) noexcept {
        const std::size_t i = find_slot(ref);
        if (i == kNone) return false;
        // If the next slot is empty, no probe chain continues past slot i, so it
        // can become Empty instead of a tombstone. A cheap way to create fewer
        // tombstones; correctness doesn't depend on it.
        if (slots_[(i + 1) & mask_].state == State::Empty) {
            slots_[i].state = State::Empty;
        } else {
            slots_[i].state = State::Tombstone;
            ++tombstones_;
        }
        --size_;
        return true;
    }

    std::size_t size() const { return size_; }
    std::size_t capacity() const { return slots_.size(); }
    std::size_t tombstones() const { return tombstones_; }
    std::uint64_t rebuilds() const { return rebuilds_; }

    // Where `ref`'s probe sequence starts. Fibonacci hashing: multiply by 2^64/phi
    // and keep the TOP bits, which depend on every bit of the key. Order references
    // are nearly sequential, and this spreads them evenly. Public for tests.
    std::size_t home_slot(std::uint64_t ref) const {
        return static_cast<std::size_t>((ref * 0x9E3779B97F4A7C15ull) >> shift_);
    }

private:
    enum class State : std::uint8_t { Empty = 0, Full, Tombstone };  // Empty must be 0

    struct Slot {
        std::uint64_t ref = 0;
        Order order{};
        State state = State::Empty;
    };

    static constexpr std::size_t kNone = ~std::size_t{0};

    // Index of the slot holding `ref`, or kNone. Skips tombstones; stops at the
    // first Empty slot. One always exists because used slots <= 3/4 capacity.
    std::size_t find_slot(std::uint64_t ref) const noexcept {
        for (std::size_t i = home_slot(ref);; i = (i + 1) & mask_) {
            const Slot& slot = slots_[i];
            if (slot.state == State::Empty) return kNone;
            if (slot.state == State::Full && slot.ref == ref) return i;
        }
    }

    // Re-insert every live entry into the spare array (which has no tombstones),
    // then swap the arrays. HugeBuffer::swap just exchanges pointers: no allocation.
    void rebuild() noexcept {
        for (Slot& slot : spare_) slot.state = State::Empty;
        for (const Slot& slot : slots_) {
            if (slot.state != State::Full) continue;
            std::size_t i = home_slot(slot.ref);
            while (spare_[i].state != State::Empty) i = (i + 1) & mask_;
            spare_[i] = slot;
        }
        slots_.swap(spare_);
        tombstones_ = 0;
        ++rebuilds_;
    }

    HugeBuffer<Slot> slots_;
    HugeBuffer<Slot> spare_;  // same size as slots_, used only by rebuild()
    std::size_t mask_ = 0;
    int shift_ = 0;
    std::size_t max_live_ = 0;  // live entries allowed (half the capacity)
    std::size_t max_used_ = 0;  // live + tombstones before a rebuild
    std::size_t size_ = 0;
    std::size_t tombstones_ = 0;
    std::uint64_t rebuilds_ = 0;
};

}  // namespace itch
