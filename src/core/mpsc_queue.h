#pragma once
// ============================================================================
// Lock-Free Multi-Producer Single-Consumer (MPSC) Queue
// ============================================================================
// Intrusive linked-list based MPSC queue (Dmitry Vyukov's algorithm).
// Multiple network threads can push commands; the game loop consumes them
// without ever taking a lock.
//
// This is the same pattern used in HFT matching engines where multiple
// gateway threads feed orders into a single sequencer thread.
// ============================================================================

#include <atomic>
#include <cstddef>
#include <optional>
#include <utility>

namespace maze::core {

/// Node that can be pushed into the MPSC queue.
/// Objects that go through the queue should embed or inherit from this.
template<typename T>
struct MPSCNode {
    std::atomic<MPSCNode*> next{nullptr};
    T data;

    MPSCNode() = default;
    explicit MPSCNode(const T& d) : data(d) {}
    explicit MPSCNode(T&& d) : data(std::move(d)) {}
};

/// Lock-free MPSC queue (Vyukov unbounded).
/// Multiple producers can push concurrently; single consumer pops.
template<typename T>
class MPSCQueue {
public:
    MPSCQueue() {
        // Sentinel node — the queue always has at least one node
        stub_.next.store(nullptr, std::memory_order_relaxed);
        head_.store(&stub_, std::memory_order_relaxed);
        tail_ = &stub_;
    }

    ~MPSCQueue() {
        // Drain remaining nodes
        while (try_pop()) {}
    }

    MPSCQueue(const MPSCQueue&) = delete;
    MPSCQueue& operator=(const MPSCQueue&) = delete;

    /// Push a value. Thread-safe for multiple producers.
    void push(T value) {
        auto* node = new MPSCNode<T>(std::move(value));
        push_node(node);
    }

    /// Push a pre-allocated node. Thread-safe for multiple producers.
    void push_node(MPSCNode<T>* node) {
        node->next.store(nullptr, std::memory_order_relaxed);

        // Atomically swap the head to point to our new node.
        // The previous head's next pointer will be set to our node.
        MPSCNode<T>* prev = head_.exchange(node, std::memory_order_acq_rel);
        prev->next.store(node, std::memory_order_release);
    }

    /// Pop a value. ONLY call from the consumer thread.
    std::optional<T> try_pop() {
        MPSCNode<T>* tail = tail_;
        MPSCNode<T>* next = tail->next.load(std::memory_order_acquire);

        if (tail == &stub_) {
            if (next == nullptr) {
                return std::nullopt;  // Queue empty
            }
            // Skip past the stub
            tail_ = next;
            tail = next;
            next = tail->next.load(std::memory_order_acquire);
        }

        if (next != nullptr) {
            tail_ = next;
            T data = std::move(tail->data);
            delete tail;
            return data;
        }

        // Only one element left, and it's the current tail.
        // Check if head equals tail — if so, re-insert stub.
        MPSCNode<T>* head = head_.load(std::memory_order_acquire);
        if (tail != head) {
            // A producer is in the middle of pushing — spin briefly
            return std::nullopt;
        }

        // Re-insert the stub to prepare for future pushes
        push_node(&stub_);

        next = tail->next.load(std::memory_order_acquire);
        if (next != nullptr) {
            tail_ = next;
            T data = std::move(tail->data);
            delete tail;
            return data;
        }

        return std::nullopt;
    }

    /// Check if empty (approximate).
    [[nodiscard]] bool empty() const noexcept {
        MPSCNode<T>* tail = tail_;
        MPSCNode<T>* next = tail->next.load(std::memory_order_acquire);
        return (tail == &stub_ && next == nullptr);
    }

private:
    alignas(64) std::atomic<MPSCNode<T>*> head_;
    alignas(64) MPSCNode<T>* tail_;
    MPSCNode<T> stub_;
};

} // namespace maze::core
