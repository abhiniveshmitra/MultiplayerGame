#pragma once
// ============================================================================
// Object Pool — ABA-Safe Lock-Free Pre-Allocated Recycling
// ============================================================================
// Eliminates malloc/free from hot paths using a tagged 64-bit Treiber stack:
//   upper 32 bits = generation tag (prevents classic pointer-CAS ABA problem)
//   lower 32 bits = slot index (INVALID_IDX = empty)
// ============================================================================

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>

#include "core/cpu_hint.h"

namespace maze::core {

template<typename T, std::size_t N>
class ObjectPool {
    static_assert(N > 0 && N < 0xFFFFFFFFULL, "ObjectPool capacity out of range");

    static constexpr std::uint32_t INVALID_IDX = 0xFFFFFFFFU;

    struct Slot {
        alignas(T) unsigned char storage[sizeof(T)]{};
        std::atomic<std::uint32_t> next_idx{INVALID_IDX};
        std::atomic<bool> in_use{false};
    };

    static constexpr std::uint64_t pack(std::uint32_t idx, std::uint32_t tag) noexcept {
        return (static_cast<std::uint64_t>(tag) << 32) | static_cast<std::uint64_t>(idx);
    }

    static constexpr std::uint32_t unpack_idx(std::uint64_t val) noexcept {
        return static_cast<std::uint32_t>(val & 0xFFFFFFFFULL);
    }

    static constexpr std::uint32_t unpack_tag(std::uint64_t val) noexcept {
        return static_cast<std::uint32_t>(val >> 32);
    }

public:
    ObjectPool() noexcept {
        for (std::size_t i = 0; i < N - 1; ++i) {
            slots_[i].next_idx.store(static_cast<std::uint32_t>(i + 1), std::memory_order_relaxed);
        }
        slots_[N - 1].next_idx.store(INVALID_IDX, std::memory_order_relaxed);
        free_head_.store(pack(0, 0), std::memory_order_relaxed);
    }

    ~ObjectPool() {
        for (auto& slot : slots_) {
            if (slot.in_use.load(std::memory_order_relaxed)) {
                std::launder(reinterpret_cast<T*>(slot.storage))->~T();
            }
        }
    }

    ObjectPool(const ObjectPool&) = delete;
    ObjectPool& operator=(const ObjectPool&) = delete;

    /// Allocate & construct an object from the pool. Returns nullptr if full.
    template<typename... Args>
    T* allocate(Args&&... args) {
        std::uint64_t head = free_head_.load(std::memory_order_acquire);
        for (;;) {
            const std::uint32_t idx = unpack_idx(head);
            if (idx == INVALID_IDX) {
                return nullptr;
            }
            const std::uint32_t next = slots_[idx].next_idx.load(std::memory_order_relaxed);
            const std::uint64_t desired = pack(next, unpack_tag(head) + 1);
            if (free_head_.compare_exchange_weak(head, desired,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                slots_[idx].in_use.store(true, std::memory_order_relaxed);
                return ::new (static_cast<void*>(slots_[idx].storage)) T(std::forward<Args>(args)...);
            }
            cpu_pause();
        }
    }

    /// Destroy & return an object allocated from this pool.
    void deallocate(T* ptr) noexcept {
        if (!ptr) return;

        const auto* base = reinterpret_cast<const unsigned char*>(slots_.data());
        const auto* raw = reinterpret_cast<const unsigned char*>(ptr);
        const std::uint32_t idx = static_cast<std::uint32_t>(
            static_cast<std::size_t>(raw - base) / sizeof(Slot));

        ptr->~T();
        slots_[idx].in_use.store(false, std::memory_order_relaxed);

        std::uint64_t head = free_head_.load(std::memory_order_relaxed);
        for (;;) {
            slots_[idx].next_idx.store(unpack_idx(head), std::memory_order_relaxed);
            const std::uint64_t desired = pack(idx, unpack_tag(head) + 1);
            if (free_head_.compare_exchange_weak(head, desired,
                    std::memory_order_release, std::memory_order_relaxed)) {
                return;
            }
            cpu_pause();
        }
    }

    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return N; }

private:
    alignas(CACHE_LINE_SIZE) std::atomic<std::uint64_t> free_head_{0};
    alignas(CACHE_LINE_SIZE) std::array<Slot, N> slots_{};
};

} // namespace maze::core
