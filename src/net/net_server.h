#pragma once
// ============================================================================
// ENet-based Network Server — Single-Owner, Zero-Alloc, Hardened
// ============================================================================
// - Sole ENetHost* owner on the dedicated network thread (zero mutexes)
// - ENet packet structs backed by SegregatedSlabAllocator callbacks
// - Outbound payloads use ENET_PACKET_FLAG_NO_ALLOCATE from a fixed ring pool
// - Strict payload_len validation + protocol_version forwarded on Join
// - Ephemeral port 0 supported (query via bound_port())
// - Tunable SO_RCVBUF / SO_SNDBUF socket buffer sizes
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
    uint8_t protocol_version = 0;  // Forwarded from MsgHeader::flags on Join
    uint16_t slot = 0;
    uint32_t session_id = 0;
    alignas(8) uint8_t payload[PAYLOAD_SIZE]{};

    proto::JoinMsg& join() noexcept { return *reinterpret_cast<proto::JoinMsg*>(payload); }
    const proto::JoinMsg& join() const noexcept { return *reinterpret_cast<const proto::JoinMsg*>(payload); }
    proto::MoveMsg& move() noexcept { return *reinterpret_cast<proto::MoveMsg*>(payload); }
    const proto::MoveMsg& move() const noexcept { return *reinterpret_cast<const proto::MoveMsg*>(payload); }
};

struct WorldSnapshot {
    proto::StateSnapHeader header{};
    proto::PlayerState players[proto::MAX_PLAYERS]{};
};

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
    static constexpr std::size_t PKT_POOL_SLOTS = 256;

    explicit NetServer(uint16_t port, bool busy_poll = false, int socket_buf_kb = 1024);
    ~NetServer();

    NetServer(const NetServer&) = delete;
    NetServer& operator=(const NetServer&) = delete;

    void set_maze_bytes(const uint8_t* data, std::size_t len);
    void start();
    void stop();

    bool poll_command(NetCommand& out) noexcept;
    void publish_snapshot(const WorldSnapshot& snap) noexcept;

    bool send_welcome(uint16_t slot, uint32_t session_id, const proto::WelcomeMsg& msg) noexcept;
    bool send_kick(uint16_t slot, uint32_t session_id, const proto::KickMsg& msg) noexcept;
    bool broadcast_game_over(const proto::GameOverMsg& msg) noexcept;
    bool disconnect_slot(uint16_t slot, uint32_t session_id) noexcept;

    [[nodiscard]] uint16_t bound_port() const noexcept { return bound_port_; }
    [[nodiscard]] std::size_t client_count() const noexcept {
        return client_count_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t packets_in() const noexcept {
        return packets_in_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t packets_out() const noexcept {
        return packets_out_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t malformed_packets() const noexcept {
        return malformed_packets_.load(std::memory_order_relaxed);
    }

private:
    struct PooledBuffer {
        NetServer* owner = nullptr;
        uint32_t index = 0;
        uint8_t data[proto::MAX_PACKET_BYTES]{};
    };

    static void ENET_CALLBACK release_packet_buffer(ENetPacket* pkt);
    ENetPacket* create_pooled_packet(std::size_t len, enet_uint32 flags, PooledBuffer*& out_buf);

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
    std::array<PooledBuffer, PKT_POOL_SLOTS> pkt_pool_{};
    std::array<uint32_t, PKT_POOL_SLOTS> free_stack_{};
    std::size_t free_top_ = 0;
    std::vector<uint8_t> maze_bytes_;
    uint32_t next_session_id_ = 1;

    uint16_t port_ = 0;
    uint16_t bound_port_ = 0;
    bool busy_poll_ = false;
    std::atomic<bool> running_{false};
    std::thread net_thread_;

    core::SPSCQueue<NetCommand, 4096> inbound_q_;
    core::SPSCQueue<OutboundCmd, 1024> outbound_q_;
    core::SeqLock<WorldSnapshot> snapshot_lock_;

    std::atomic<std::size_t> client_count_{0};
    std::atomic<uint64_t> packets_in_{0};
    std::atomic<uint64_t> packets_out_{0};
    std::atomic<uint64_t> malformed_packets_{0};
};

} // namespace maze::net
