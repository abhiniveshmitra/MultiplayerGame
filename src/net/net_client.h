#pragma once
// ============================================================================
// ENet-based Network Client — Single-Owner, Zero-Alloc, Hardened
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

struct ClientSnapshot {
    proto::StateSnapHeader header{};
    proto::PlayerState players[proto::MAX_PLAYERS]{};
};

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

struct OutboundClientMsg {
    bool reliable = false;
    uint16_t len = 0;
    uint8_t data[64]{};
};

class NetClient {
public:
    static constexpr std::size_t PKT_POOL_SLOTS = 64;

    explicit NetClient(int socket_buf_kb = 256);
    ~NetClient();

    NetClient(const NetClient&) = delete;
    NetClient& operator=(const NetClient&) = delete;

    void set_wakeup_callback(std::function<void()> cb);
    bool connect(const std::string& host, uint16_t port, uint32_t timeout_ms = 5000);
    void start();
    void stop();

    bool send(const uint8_t* data, std::size_t len, bool reliable) noexcept;
    bool poll_control(ControlEvent& out) noexcept;
    bool load_latest_snapshot(uint32_t& last_seq, ClientSnapshot& out) const noexcept;

    [[nodiscard]] bool is_connected() const noexcept {
        return connected_.load(std::memory_order_relaxed);
    }

private:
    struct PooledBuffer {
        NetClient* owner = nullptr;
        uint32_t index = 0;
        uint8_t data[64]{};
    };

    static void ENET_CALLBACK release_packet_buffer(ENetPacket* pkt);
    ENetPacket* create_pooled_packet(const uint8_t* src, std::size_t len, enet_uint32 flags);

    void receive_loop();
    void drain_outbound();
    void handle_receive(ENetEvent& event);
    void notify_ui();

    ENetHost* client_ = nullptr;
    ENetPeer* server_peer_ = nullptr;
    std::array<PooledBuffer, PKT_POOL_SLOTS> pkt_pool_{};
    std::array<uint32_t, PKT_POOL_SLOTS> free_stack_{};
    std::size_t free_top_ = 0;

    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::thread recv_thread_;
    std::function<void()> wakeup_cb_;
    uint64_t last_wakeup_us_ = 0;

    core::SeqLock<ClientSnapshot> snapshot_lock_;
    core::SPSCQueue<ControlEvent, 32> control_q_;
    core::SPSCQueue<OutboundClientMsg, 256> outbound_q_;
};

} // namespace maze::net
