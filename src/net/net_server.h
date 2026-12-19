#pragma once
// ============================================================================
// ENet-based Network Server — Single-Owner Thread, Zero Mutexes
// ============================================================================
// Architecture (HFT-adjacent):
//   - Network thread is the SOLE owner of ENetHost* and peer table (no locks,
//     no ENet thread-safety races)
//   - Inbound packets  : net thread -> SPSCQueue<NetCommand, 4096> -> game loop
//   - Outbound control : game loop  -> SPSCQueue<OutboundCmd, 1024> -> net thread
//   - Outbound state   : game loop  -> SeqLock<WorldSnapshot> -> net thread
//     (conflated feed: net thread always broadcasts the freshest snapshot and
//      never stalls the simulation tick)
//   - Generational session_id prevents stale packets/commands from ever hitting
//     a newly connected player who reuses the same dense slot
// ============================================================================

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include <enet/enet.h>

#include "core/protocol.h"
#include "core/seqlock.h"
#include "core/spsc_queue.h"

namespace maze::net {

/// Inbound command pushed from network thread to game loop (trivially copyable).
struct NetCommand {
    enum class Kind : uint8_t {
        Join       = 0,
        Move       = 1,
        Disconnect = 2,
    };

    static constexpr std::size_t PAYLOAD_SIZE =
        sizeof(proto::JoinMsg) > sizeof(proto::MoveMsg)
            ? sizeof(proto::JoinMsg) : sizeof(proto::MoveMsg);

    Kind kind = Kind::Join;
    uint8_t reserved = 0;
    uint16_t slot = 0;
    uint32_t session_id = 0;
    uint8_t payload[PAYLOAD_SIZE]{};

    proto::JoinMsg& join() noexcept { return *reinterpret_cast<proto::JoinMsg*>(payload); }
    const proto::JoinMsg& join() const noexcept { return *reinterpret_cast<const proto::JoinMsg*>(payload); }
    proto::MoveMsg& move() noexcept { return *reinterpret_cast<proto::MoveMsg*>(payload); }
    const proto::MoveMsg& move() const noexcept { return *reinterpret_cast<const proto::MoveMsg*>(payload); }
};

/// Conflated world snapshot written by game loop, read by network thread.
struct WorldSnapshot {
    proto::StateSnapHeader header{};
    proto::PlayerState players[proto::MAX_PLAYERS]{};
};

/// Targeted / reliable command pushed from game loop to network thread.
struct OutboundCmd {
    enum class Kind : uint8_t {
        SendWelcome       = 0,
        SendKick          = 1,
        BroadcastGameOver = 2,
        DisconnectSlot    = 3,
    };

    Kind kind = Kind::SendKick;
    uint8_t reserved = 0;
    uint16_t slot = 0;
    uint32_t session_id = 0;
    uint8_t payload[sizeof(proto::KickMsg)]{};
};

class NetServer {
public:
    static constexpr std::size_t MAX_PEERS = proto::MAX_PLAYERS;

    explicit NetServer(uint16_t port, bool busy_poll = false);
    ~NetServer();

    NetServer(const NetServer&) = delete;
    NetServer& operator=(const NetServer&) = delete;

    /// Store immutable maze layout before start() so Welcome packets stay small
    /// inside the lock-free outbound queue.
    void set_maze_bytes(const uint8_t* data, std::size_t len);

    /// Start the dedicated network thread.
    void start();

    /// Request stop, drain final outbound messages (e.g. GameOver), and join.
    void stop();

    /// Zero-copy pop of next inbound command (game loop thread ONLY).
    bool poll_command(NetCommand& out) noexcept;

    /// Publish latest world snapshot via SeqLock (game loop thread ONLY).
    void publish_snapshot(const WorldSnapshot& snap) noexcept;

    /// Queue a Welcome packet for a peer slot (game loop thread ONLY).
    bool send_welcome(uint16_t slot, uint32_t session_id, const proto::WelcomeMsg& msg) noexcept;

    /// Queue a Kick packet + disconnect (game loop thread ONLY).
    bool send_kick(uint16_t slot, uint32_t session_id, const proto::KickMsg& msg) noexcept;

    /// Queue a reliable GameOver broadcast (game loop thread ONLY).
    bool broadcast_game_over(const proto::GameOverMsg& msg) noexcept;

    /// Disconnect a peer slot (game loop thread ONLY).
    bool disconnect_slot(uint16_t slot, uint32_t session_id) noexcept;

    [[nodiscard]] std::size_t client_count() const noexcept {
        return client_count_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t packets_in() const noexcept {
        return packets_in_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t packets_out() const noexcept {
        return packets_out_.load(std::memory_order_relaxed);
    }

private:
    void network_loop();
    void drain_outbound();
    void broadcast_latest_snapshot(uint32_t& last_seq, WorldSnapshot& scratch);
    void handle_connect(ENetEvent& event);
    void handle_receive(ENetEvent& event);
    void handle_disconnect(ENetEvent& event);
    void handle_event(ENetEvent& event);
    int allocate_slot() const noexcept;

    // Owned exclusively by the network thread after start()
    ENetHost* host_ = nullptr;
    std::array<ENetPeer*, MAX_PEERS> peers_{};
    std::array<uint32_t, MAX_PEERS> sessions_{};
    std::array<uint8_t, proto::MAX_PACKET_BYTES> send_buffer_{};
    std::vector<uint8_t> maze_bytes_;  // Immutable once start() is called
    uint32_t next_session_id_ = 1;

    // Configuration / lifecycle
    uint16_t port_ = 0;
    bool busy_poll_ = false;
    std::atomic<bool> running_{false};
    std::thread net_thread_;

    // Lock-free inter-thread channels (zero mutexes, zero heap allocations)
    core::SPSCQueue<NetCommand, 4096> inbound_q_;
    core::SPSCQueue<OutboundCmd, 1024> outbound_q_;
    core::SeqLock<WorldSnapshot> snapshot_lock_;

    // Telemetry counters
    std::atomic<std::size_t> client_count_{0};
    std::atomic<uint64_t> packets_in_{0};
    std::atomic<uint64_t> packets_out_{0};
};

} // namespace maze::net
