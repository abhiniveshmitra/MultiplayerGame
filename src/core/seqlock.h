#pragma once
// ============================================================================
// Sequence Lock (SeqLock) — C++20 memory-model-sound (x86_64 & ARM64)
// ============================================================================
// - Single writer NEVER blocks, readers never block the writer
// - Data is stored in atomic 64-bit words accessed with relaxed ordering and
//   ordered by explicit release/acquire fences (avoids formal C++20 data-race
//   UB from memcpy on non-atomic storage and prevents hoisting on ARM64)
// - try_load_if_newer() lets poll loops detect updates in a single load
// ============================================================================

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include "core/cpu_hint.h"

namespace maze::core {

template<typename T>
class SeqLock {
    static_assert(std::is_trivially_copyable_v<T>,
                  "SeqLock<T> requires T to be trivially copyable");

    static constexpr std::size_t WORD_COUNT = (sizeof(T) + sizeof(std::uint64_t) - 1) / sizeof(std::uint64_t);

public:
    SeqLock() noexcept {
        for (auto& w : words_) {
            w.store(0, std::memory_order_relaxed);
        }
    }

    explicit SeqLock(const T& initial) noexcept {
        std::array<std::uint64_t, WORD_COUNT> tmp{};
        std::memcpy(tmp.data(), static_cast<const void*>(&initial), sizeof(T));
        for (std::size_t i = 0; i < WORD_COUNT; ++i) {
            words_[i].store(tmp[i], std::memory_order_relaxed);
        }
    }

    /// Write a new snapshot. Single writer thread ONLY.
    void store(const T& value) noexcept {
        std::array<std::uint64_t, WORD_COUNT> tmp{};
        std::memcpy(tmp.data(), static_cast<const void*>(&value), sizeof(T));

        const std::uint32_t seq0 = seq_.load(std::memory_order_relaxed);
        seq_.store(seq0 + 1, std::memory_order_relaxed);          // Odd: write starting
        std::atomic_thread_fence(std::memory_order_release);      // Order seq0+1 before payload stores

        for (std::size_t i = 0; i < WORD_COUNT; ++i) {
            words_[i].store(tmp[i], std::memory_order_relaxed);
        }

        seq_.store(seq0 + 2, std::memory_order_release);          // Even: payload visible before seq0+2
    }

    /// Load a consistent snapshot into `out` (spins only during concurrent write).
    void load(T& out) const noexcept {
        std::array<std::uint64_t, WORD_COUNT> tmp{};
        std::uint32_t seq0 = 0;
        std::uint32_t seq1 = 0;

        do {
            seq0 = seq_.load(std::memory_order_acquire);
            if (seq0 & 1U) {
                cpu_pause();
                continue;
            }

            for (std::size_t i = 0; i < WORD_COUNT; ++i) {
                tmp[i] = words_[i].load(std::memory_order_relaxed);
            }

            std::atomic_thread_fence(std::memory_order_acquire);  // Order payload loads before seq1
            seq1 = seq_.load(std::memory_order_relaxed);
        } while ((seq0 & 1U) || (seq0 != seq1));

        std::memcpy(static_cast<void*>(&out), tmp.data(), sizeof(T));
    }

    /// Load a consistent snapshot by value.
    [[nodiscard]] T load() const noexcept {
        T result{};
        load(result);
        return result;
    }

    /// Load only if a newer completed snapshot exists than `last_seq`.
    /// Returns true and updates `last_seq` & `out` if updated; false otherwise.
    bool try_load_if_newer(std::uint32_t& last_seq, T& out) const noexcept {
        const std::uint32_t current = seq_.load(std::memory_order_acquire);
        if (current == last_seq || (current & 1U)) {
            return false;
        }

        std::array<std::uint64_t, WORD_COUNT> tmp{};
        std::uint32_t seq0 = current;
        std::uint32_t seq1 = 0;

        for (;;) {
            if (seq0 == last_seq || (seq0 & 1U)) {
                return false;
            }

            for (std::size_t i = 0; i < WORD_COUNT; ++i) {
                tmp[i] = words_[i].load(std::memory_order_relaxed);
            }

            std::atomic_thread_fence(std::memory_order_acquire);
            seq1 = seq_.load(std::memory_order_relaxed);
            if (seq0 == seq1) {
                last_seq = seq0;
                std::memcpy(static_cast<void*>(&out), tmp.data(), sizeof(T));
                return true;
            }
            cpu_pause();
            seq0 = seq_.load(std::memory_order_acquire);
        }
    }

    /// Current sequence counter (even = stable, odd = writer active).
    [[nodiscard]] std::uint32_t sequence() const noexcept {
        return seq_.load(std::memory_order_relaxed);
    }

private:
    alignas(CACHE_LINE_SIZE) std::atomic<std::uint32_t> seq_{0};
    alignas(CACHE_LINE_SIZE) std::array<std::atomic<std::uint64_t>, WORD_COUNT> words_{};
};

} // namespace maze::core
