#pragma once
// ============================================================================
// Object Pool — Pre-allocated, lock-free object recycling
// ============================================================================
// Eliminates malloc/free from the game loop hot path.
// Uses a lock-free free-list with compare-and-swap.
// In HFT: every nanosecond matters — heap allocation is the enemy.
// ============================================================================

#include <atomic>
#include <array>
#include <cstddef>
#include <cassert>
#include <new>
#include <utility>

namespace maze::core {

template<typename T, std::size_t N>
class ObjectPool {
    struct Slot {
        alignas(T) unsigned char storage[sizeof(T)];
        std::atomic<Slot*> next{nullptr};
        bool in_use{false};
    };

public:
    ObjectPool() {
        // Build the free list
        free_head_.store(&slots_[0], std::memory_order_relaxed);
        for (std::size_t i = 0; i < N - 1; ++i) {
            slots_[i].next.store(&slots_[i + 1], std::memory_order_relaxed);
        }
        slots_[N - 1].next.store(nullptr, std::memory_order_relaxed);
    }

    ~ObjectPool() {
        // Destroy any in-use objects
        for (auto& slot : slots_) {
            if (slot.in_use) {
                reinterpret_cast<T*>(slot.storage)->~T();
            }
        }
    }

    ObjectPool(const ObjectPool&) = delete;
    ObjectPool& operator=(const ObjectPool&) = delete;

    /// Allocate an object from the pool. Returns nullptr if pool is exhausted.
    template<typename... Args>
    T* allocate(Args&&... args) {
        Slot* slot = pop_free();
        if (!slot) return nullptr;

        slot->in_use = true;
        return new (slot->storage) T(std::forward<Args>(args)...);
    }

    /// Return an object to the pool.
    void deallocate(T* ptr) {
        if (!ptr) return;

        // Find the slot from the pointer
        auto* raw = reinterpret_cast<unsigned char*>(ptr);
        // The storage is at offset 0 in Slot, so ptr == &slot.storage
        auto* slot = reinterpret_cast<Slot*>(raw);

        ptr->~T();
        slot->in_use = false;
        push_free(slot);
    }

    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return N; }

private:
    Slot* pop_free() {
        Slot* head = free_head_.load(std::memory_order_acquire);
        while (head) {
            Slot* next = head->next.load(std::memory_order_relaxed);
            if (free_head_.compare_exchange_weak(head, next,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                return head;
            }
            // head is updated by compare_exchange_weak on failure
        }
        return nullptr;
    }

    void push_free(Slot* slot) {
        Slot* head = free_head_.load(std::memory_order_relaxed);
        do {
            slot->next.store(head, std::memory_order_relaxed);
        } while (!free_head_.compare_exchange_weak(head, slot,
                    std::memory_order_release, std::memory_order_relaxed));
    }

    alignas(64) std::atomic<Slot*> free_head_;
    std::array<Slot, N> slots_;
};

} // namespace maze::core
