#pragma once
// ============================================================================
// ENet-based Network Client — Single-Owner Thread, Zero Heap Per Packet
// ============================================================================
// - Network thread is the SOLE owner of ENetHost* / ENetPeer* once start()
//   is called (no ENet thread-safety races, no mutexes)
// - Inbound state snapshots: conflated SeqLock<ClientSnapshot> (always fresh)
// - Inbound control events : fixed-buffer SPSCQueue<ControlEvent, 32>
// - Outbound messages      : fixed-buffer SPSCQueue<OutboundClientMsg, 256>
// - Instant wakeup callback triggers UI redraw right when packets land
// ============================================================================

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <thread>

#include <enet/enet.h>

#include "core/protocol.h"
#include "core/seqlock.h"
#include "core/spsc_queue.h"

namespace maze::net {

/// Conflated snapshot pushed from network thread to UI/game loop via SeqLock.
struct ClientSnapshot {
    proto::StateSnapHeader header{};
    proto::PlayerState players[proto::MAX_PLAYERS]{};
};

/// Reliable control event (Welcome, GameOver, Kick, Disconnect) — no heap alloc.
struct ControlEvent {
    enum class Kind : uint8_t {
        Welcome      = 0,
        GameOver     = 1,
        Kick         = 2,
        Disconnected = 3,
    };

    Kind kind = Kind::Disconnected;
    uint16_t len = 0;
    uint8_t data[proto::MAX_PACKET_BYTES]{};
};

/// Fixed-size outbound message pushed from input/UI thread to network thread.
struct OutboundClientMsg {
    bool reliable = false;
    uint16_t len = 0;
    uint8_t data[64]{};
};

class NetClient {
public:
    NetClient();
    ~NetClient();

    NetClient(const NetClient&) = delete;
    NetClient& operator=(const NetClient&) = delete;

    /// Set callback invoked when new state or control data arrives (before start).
    void set_wakeup_callback(std::function<void()> cb);

    /// Connect synchronously to server (call before start()).
    bool connect(const std::string& host, uint16_t port, uint32_t timeout_ms = 5000);

    /// Start the dedicated network thread.
    void start();

    /// Stop network thread and disconnect cleanly.
    void stop();

    /// Queue raw message for immediate send on the network thread (lock-free).
    bool send(const uint8_t* data, std::size_t len, bool reliable) noexcept;

    /// Zero-copy pop of next reliable control event.
    bool poll_control(ControlEvent& out) noexcept;

    /// Read latest snapshot only if newer than `last_seq`.
    bool load_latest_snapshot(uint32_t& last_seq, ClientSnapshot& out) const noexcept;

    [[nodiscard]] bool is_connected() const noexcept {
        return connected_.load(std::memory_order_relaxed);
    }

private:
    void receive_loop();
    void drain_outbound();
    void handle_receive(ENetEvent& event);
    void notify_ui();

    // Owned by main thread before start() & after stop(); network thread in between.
    ENetHost* client_ = nullptr;
    ENetPeer* server_peer_ = nullptr;

    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::thread recv_thread_;
    std::function<void()> wakeup_cb_;
    uint64_t last_wakeup_us_ = 0;

    // Lock-free inter-thread channels
    core::SeqLock<ClientSnapshot> snapshot_lock_;
    core::SPSCQueue<ControlEvent, 32> control_q_;
    core::SPSCQueue<OutboundClientMsg, 256> outbound_q_;
};

} // namespace maze::net
