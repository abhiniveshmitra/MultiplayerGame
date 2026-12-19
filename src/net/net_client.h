#pragma once
// ============================================================================
// ENet-based Network Client
// ============================================================================
// Connects to game server, receives state snapshots.
// Receives are pushed to an SPSC queue for the render thread.
// Sends moves as unreliable packets for minimum latency.
// ============================================================================

#include <enet/enet.h>
#include <thread>
#include <atomic>
#include <cstdint>
#include <string>
#include <functional>
#include <optional>
#include <vector>

#include "core/protocol.h"
#include "core/spsc_queue.h"

namespace maze::net {

/// Data received from server, consumed by the client game/render loop.
struct NetEvent {
    proto::MsgType type;
    std::vector<uint8_t> data;  // Raw packet data (header included)

    NetEvent() : type(proto::MsgType::Join) {}
    NetEvent(proto::MsgType t, const uint8_t* d, std::size_t len)
        : type(t), data(d, d + len) {}
};

class NetClient {
public:
    NetClient();
    ~NetClient();

    NetClient(const NetClient&) = delete;
    NetClient& operator=(const NetClient&) = delete;

    /// Connect to server. Returns true if connection established.
    bool connect(const std::string& host, uint16_t port, uint32_t timeout_ms = 5000);

    /// Start the receive thread.
    void start();

    /// Stop and disconnect.
    void stop();

    /// Send raw data to server.
    void send(const uint8_t* data, std::size_t len, bool reliable);

    /// Poll for the next received event (client game loop calls this).
    std::optional<NetEvent> poll_event();

    /// Check if connected.
    [[nodiscard]] bool is_connected() const;

private:
    void receive_loop();

    ENetHost* client_ = nullptr;
    ENetPeer* server_peer_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::thread recv_thread_;

    // SPSC queue: network thread → render/game loop
    // 4096 slots should be more than enough for ~60 snapshots/sec
    maze::core::SPSCQueue<NetEvent, 4096> event_queue_;
};

} // namespace maze::net
