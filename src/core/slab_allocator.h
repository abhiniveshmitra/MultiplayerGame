#pragma once
// ============================================================================
// Thread-Safe Segregated Slab Allocator — ABA-Safe Tagged Free Lists
// ============================================================================
// Backs ENet's malloc/free callbacks so steady-state packet structs, protocol
// commands, and small payloads hit pre-allocated cache-friendly slabs instead
// of the OS allocator. Falls back cleanly to std::malloc for oversized blocks
// or temporary exhaustion (never crashes, tracks exact fallback count).
// ============================================================================

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "core/cpu_hint.h"

namespace maze::core {

struct AllocatorStats {
    uint64_t total_allocs = 0;
    uint64_t slab_hits = 0;
    uint64_t fallback_allocs = 0;
    uint64_t total_frees = 0;
};

class SegregatedSlabAllocator {
    static constexpr uint32_t MAGIC = 0x51ABCAFEU;
    static constexpr uint32_t FALLBACK_CLASS = 0xFFFFFFFFU;
    static constexpr uint32_t INVALID_IDX = 0xFFFFFFFFU;

    struct alignas(16) BlockHeader {
        uint32_t magic = MAGIC;
        uint32_t class_idx = FALLBACK_CLASS;
        uint64_t reserved = 0;
    };
    static_assert(sizeof(BlockHeader) == 16, "BlockHeader must remain 16-byte aligned");

    template<std::size_t BlockBytes, std::size_t SlotCount>
    struct SlabClass {
        static constexpr std::size_t PAYLOAD_BYTES = BlockBytes;
        static constexpr std::size_t STRIDE = sizeof(BlockHeader) + BlockBytes;
        static_assert(SlotCount > 0 && SlotCount < 0xFFFFFFFFULL);

        struct alignas(16) Slot {
            unsigned char bytes[STRIDE]{};
        };

        std::array<Slot, SlotCount> slots{};
        std::array<std::atomic<uint32_t>, SlotCount> next_idx{};
        alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> free_head{0};

        static constexpr uint64_t pack(uint32_t idx, uint32_t tag) noexcept {
            return (static_cast<uint64_t>(tag) << 32) | idx;
        }
        static constexpr uint32_t unpack_idx(uint64_t v) noexcept {
            return static_cast<uint32_t>(v & 0xFFFFFFFFULL);
        }
        static constexpr uint32_t unpack_tag(uint64_t v) noexcept {
            return static_cast<uint32_t>(v >> 32);
        }

        SlabClass() noexcept {
            for (std::size_t i = 0; i < SlotCount - 1; ++i) {
                next_idx[i].store(static_cast<uint32_t>(i + 1), std::memory_order_relaxed);
            }
            next_idx[SlotCount - 1].store(INVALID_IDX, std::memory_order_relaxed);
            free_head.store(pack(0, 0), std::memory_order_relaxed);
        }

        void* pop(uint32_t class_id) noexcept {
            uint64_t head = free_head.load(std::memory_order_acquire);
            for (;;) {
                const uint32_t idx = unpack_idx(head);
                if (idx == INVALID_IDX) return nullptr;
                const uint32_t next = next_idx[idx].load(std::memory_order_relaxed);
                const uint64_t desired = pack(next, unpack_tag(head) + 1);
                if (free_head.compare_exchange_weak(head, desired,
                        std::memory_order_acq_rel, std::memory_order_acquire)) {
                    auto* hdr = reinterpret_cast<BlockHeader*>(slots[idx].bytes);
                    hdr->magic = MAGIC;
                    hdr->class_idx = class_id;
                    hdr->reserved = idx;
                    return slots[idx].bytes + sizeof(BlockHeader);
                }
                cpu_pause();
            }
        }

        void push(uint32_t idx) noexcept {
            uint64_t head = free_head.load(std::memory_order_relaxed);
            for (;;) {
                next_idx[idx].store(unpack_idx(head), std::memory_order_relaxed);
                const uint64_t desired = pack(idx, unpack_tag(head) + 1);
                if (free_head.compare_exchange_weak(head, desired,
                        std::memory_order_release, std::memory_order_relaxed)) {
                    return;
                }
                cpu_pause();
            }
        }
    };

public:
    SegregatedSlabAllocator() noexcept = default;
    SegregatedSlabAllocator(const SegregatedSlabAllocator&) = delete;
    SegregatedSlabAllocator& operator=(const SegregatedSlabAllocator&) = delete;

    void* allocate(std::size_t size) noexcept {
        total_allocs_.fetch_add(1, std::memory_order_relaxed);
        void* ptr = nullptr;

        if (size <= 64) {
            ptr = class64_.pop(0);
        } else if (size <= 128) {
            ptr = class128_.pop(1);
        } else if (size <= 256) {
            ptr = class256_.pop(2);
        } else if (size <= 1536) {
            ptr = class1536_.pop(3);
        }

        if (ptr) {
            slab_hits_.fetch_add(1, std::memory_order_relaxed);
            return ptr;
        }

        fallback_allocs_.fetch_add(1, std::memory_order_relaxed);
        auto* raw = static_cast<unsigned char*>(std::malloc(sizeof(BlockHeader) + size));
        if (!raw) return nullptr;
        auto* hdr = reinterpret_cast<BlockHeader*>(raw);
        hdr->magic = MAGIC;
        hdr->class_idx = FALLBACK_CLASS;
        hdr->reserved = 0;
        return raw + sizeof(BlockHeader);
    }

    void deallocate(void* ptr) noexcept {
        if (!ptr) return;
        total_frees_.fetch_add(1, std::memory_order_relaxed);

        auto* hdr = reinterpret_cast<BlockHeader*>(
            static_cast<unsigned char*>(ptr) - sizeof(BlockHeader));
        if (hdr->magic != MAGIC) {
            return;
        }

        const uint32_t idx = static_cast<uint32_t>(hdr->reserved);
        switch (hdr->class_idx) {
            case 0: class64_.push(idx); return;
            case 1: class128_.push(idx); return;
            case 2: class256_.push(idx); return;
            case 3: class1536_.push(idx); return;
            default:
                hdr->magic = 0;
                std::free(hdr);
                return;
        }
    }

    [[nodiscard]] AllocatorStats stats() const noexcept {
        return {
            total_allocs_.load(std::memory_order_relaxed),
            slab_hits_.load(std::memory_order_relaxed),
            fallback_allocs_.load(std::memory_order_relaxed),
            total_frees_.load(std::memory_order_relaxed),
        };
    }

private:
    SlabClass<64, 2048> class64_{};
    SlabClass<128, 1024> class128_{};
    SlabClass<256, 512> class256_{};
    SlabClass<1536, 256> class1536_{};

    std::atomic<uint64_t> total_allocs_{0};
    std::atomic<uint64_t> slab_hits_{0};
    std::atomic<uint64_t> fallback_allocs_{0};
    std::atomic<uint64_t> total_frees_{0};
};

} // namespace maze::core
