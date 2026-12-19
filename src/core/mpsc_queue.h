#pragma once
// ============================================================================
// Lock-Free Multi-Producer Single-Consumer (MPSC) Queue
// ============================================================================
// Intrusive linked-list MPSC queue (Dmitry Vyukov's algorithm).
// Multiple producers push concurrently via a single atomic exchange (wait-free
// producer fast path!); single consumer pops with zero locks.
// ============================================================================

#include <atomic>
#include <cstddef>
#include <optional>
#include <utility>

#include "core/cpu_hint.h"

namespace maze::core {

/// Node that can be pushed into the MPSC queue.
template<typename T>
struct MPSCNode {
    std::atomic<MPSCNode*> next{nullptr};
    T data{};

    MPSCNode() = default;
    explicit MPSCNode(const T& d) : data(d) {}
    explicit MPSCNode(T&& d) : data(std::move(d)) {}
};

/// Lock-free MPSC queue (Vyukov unbounded).
template<typename T>
class MPSCQueue {
public:
    MPSCQueue() {
        stub_.next.store(nullptr, std::memory_order_relaxed);
        head_.store(&stub_, std::memory_order_relaxed);
        tail_ = &stub_;
    }

    ~MPSCQueue() {
        T discard;
        while (try_pop(discard)) {}
    }

    MPSCQueue(const MPSCQueue&) = delete;
    MPSCQueue& operator=(const MPSCQueue&) = delete;

    /// Push a value (allocates node). Thread-safe for multiple producers.
    void push(T value) {
        auto* node = new MPSCNode<T>(std::move(value));
        push_node(node);
    }

    /// Push a pre-allocated node (zero-alloc hot path). Thread-safe.
    void push_node(MPSCNode<T>* node) noexcept {
        node->next.store(nullptr, std::memory_order_relaxed);
        MPSCNode<T>* prev = head_.exchange(node, std::memory_order_acq_rel);
        prev->next.store(node, std::memory_order_release);
    }

    /// Pop into `out`. Consumer thread ONLY.
    bool try_pop(T& out) noexcept {
        MPSCNode<T>* tail = tail_;
        MPSCNode<T>* next = tail->next.load(std::memory_order_acquire);

        if (tail == &stub_) {
            if (next == nullptr) {
                return false;
            }
            tail_ = next;
            tail = next;
            next = tail->next.load(std::memory_order_acquire);
        }

        if (next != nullptr) {
            tail_ = next;
            out = std::move(tail->data);
            delete tail;
            return true;
        }

        const MPSCNode<T>* head = head_.load(std::memory_order_acquire);
        if (tail != head) {
            return false;  // Producer in flight between exchange and next.store
        }

        push_node(&stub_);

        next = tail->next.load(std::memory_order_acquire);
        if (next != nullptr) {
            tail_ = next;
            out = std::move(tail->data);
            delete tail;
            return true;
        }

        return false;
    }

    /// Pop returning std::optional<T>. Consumer thread ONLY.
    std::optional<T> try_pop() noexcept {
        T item;
        if (!try_pop(item)) {
            return std::nullopt;
        }
        return item;
    }

    /// Approximate emptiness check.
    [[nodiscard]] bool empty() const noexcept {
        const MPSCNode<T>* tail = tail_;
        const MPSCNode<T>* next = tail->next.load(std::memory_order_acquire);
        return (tail == &stub_ && next == nullptr);
    }

private:
    alignas(CACHE_LINE_SIZE) std::atomic<MPSCNode<T>*> head_{nullptr};
    alignas(CACHE_LINE_SIZE) MPSCNode<T>* tail_{nullptr};
    alignas(CACHE_LINE_SIZE) MPSCNode<T> stub_{};
};

} // namespace maze::core
