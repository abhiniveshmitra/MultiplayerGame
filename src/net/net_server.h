#pragma once
// ============================================================================
// ENet-based Network Server
// ============================================================================
// Wraps ENet host in a dedicated network thread.
// Receives packets → pushes commands to MPSC queue
// Broadcasts state snapshots from SeqLock → serializes → sends
// ============================================================================

#include <enet/enet.h>
#include <thread>
#include <atomic>
#include <functional>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <optional>
#include <vector>
#include <mutex>

#include "core/protocol.h"
#include "core/mpsc_queue.h"

namespace maze::net {

/// Command received from network, to be processed by game loop.
struct NetCommand {
    proto::MsgType type;
    uint16_t player_id;  // 0 for JOIN (not yet assigned)
    uint32_t peer_id;    // ENet peer identifier

    // Raw payload buffer — avoids union with non-trivial member constructors.
    // Large enough for the biggest payload (JoinMsg = 32 bytes).
    static constexpr std::size_t PAYLOAD_SIZE =
        sizeof(proto::JoinMsg) > sizeof(proto::MoveMsg)
            ? sizeof(proto::JoinMsg) : sizeof(proto::MoveMsg);
    uint8_t payload[PAYLOAD_SIZE];

    NetCommand() : type(proto::MsgType::Join), player_id(0), peer_id(0) {
        std::memset(payload, 0, sizeof(payload));
    }

    // Typed accessors — zero-copy reinterpret
    proto::JoinMsg& join() { return *reinterpret_cast<proto::JoinMsg*>(payload); }
    const proto::JoinMsg& join() const { return *reinterpret_cast<const proto::JoinMsg*>(payload); }
    proto::MoveMsg& move() { return *reinterpret_cast<proto::MoveMsg*>(payload); }
    const proto::MoveMsg& move() const { return *reinterpret_cast<const proto::MoveMsg*>(payload); }
};

class NetServer {
public:
    explicit NetServer(uint16_t port, std::size_t max_clients = 32);
    ~NetServer();

    NetServer(const NetServer&) = delete;
    NetServer& operator=(const NetServer&) = delete;

    /// Start the network thread.
    void start();

    /// Stop the network thread.
    void stop();

    /// Pop the next command from the queue (game loop calls this).
    std::optional<NetCommand> poll_command();

    /// Send raw data to a specific peer.
    void send_to(uint32_t peer_id, const uint8_t* data, std::size_t len, bool reliable);

    /// Broadcast raw data to all connected peers.
    void broadcast(const uint8_t* data, std::size_t len, bool reliable);

    /// Disconnect a peer.
    void disconnect_peer(uint32_t peer_id);

    /// Get number of connected clients.
    [[nodiscard]] std::size_t client_count() const;

private:
    void network_loop();
    void handle_receive(ENetEvent& event);
    void handle_connect(ENetEvent& event);
    void handle_disconnect(ENetEvent& event);

    ENetHost* host_ = nullptr;
    std::atomic<bool> running_{false};
    std::thread net_thread_;
    uint16_t port_;
    std::size_t max_clients_;

    // MPSC queue: network thread pushes, game loop consumes
    maze::core::MPSCQueue<NetCommand> command_queue_;

    // Peer tracking (only accessed from network thread, no lock needed for reads)
    std::unordered_map<uint32_t, ENetPeer*> peers_;
    std::mutex peers_mutex_;  // Only for send operations from game thread
    std::atomic<std::size_t> client_count_{0};

    static uint32_t peer_to_id(ENetPeer* peer) {
        return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(peer) & 0xFFFFFFFF);
    }
};

} // namespace maze::net
