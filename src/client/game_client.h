#pragma once
// ============================================================================
// Game Client — Client-Side Prediction, Reconciliation & Live Telemetry HUD
// ============================================================================
// - Zero mutexes: UI thread reads conflated SeqLock snapshots & control queue
// - Instant frame-0 movement via local prediction against cached maze grid
// - Authoritative reconciliation replays unacked moves on every snapshot
// - Live end-to-end RTT (last / p50 / p99 / min) from server-echoed timestamps
// ============================================================================

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/clock.h"
#include "core/latency_stats.h"
#include "core/protocol.h"
#include "net/net_client.h"

namespace maze::client {

struct ClientConfig {
    std::string server_ip = "127.0.0.1";
    uint16_t port = 8080;
    std::string player_name = "Player";
};

struct LocalPlayerInfo {
    uint16_t id = 0;
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t score = 0;
    char name[16]{};
    bool active = false;
};

struct PendingMove {
    uint32_t sequence = 0;
    proto::Dir direction = proto::Dir::None;
};

struct TrailPoint {
    int x = -1;
    int y = -1;
};

struct LocalGameState {
    std::array<LocalPlayerInfo, proto::MAX_PLAYERS> players{};
    int player_count = 0;

    uint16_t my_id = 0;
    uint16_t auth_x = 0;
    uint16_t auth_y = 0;
    uint16_t predicted_x = 0;
    uint16_t predicted_y = 0;
    uint16_t my_score = 0;

    std::array<proto::TreasureState, proto::MAX_TREASURES> treasures{};
    std::vector<uint8_t> maze_data;
    int maze_width = 0;
    int maze_height = 0;

    uint32_t server_tick = 0;
    uint16_t server_tick_rate = 0;
    uint16_t server_tick_proc_us = 0;
    uint16_t time_remaining = 0;

    uint32_t last_ack_seq = 0;
    uint64_t reconciliations = 0;

    bool connected = false;
    bool welcomed = false;
    bool disconnected = false;
    bool game_over = false;
    std::string status_message;

    uint16_t winner_id = 0;
    uint16_t winner_score = 0;
    char winner_name[16]{};
};

class GameClient {
public:
    explicit GameClient(const ClientConfig& config);
    ~GameClient();

    GameClient(const GameClient&) = delete;
    GameClient& operator=(const GameClient&) = delete;

    void run();

private:
    void send_join();
    void send_move(proto::Dir dir);
    void process_network();
    void handle_welcome(const uint8_t* data, std::size_t len);
    void handle_snapshot(const net::ClientSnapshot& snap);
    void handle_game_over(const uint8_t* data, std::size_t len);
    void handle_kick(const uint8_t* data, std::size_t len);
    void reconcile_prediction(uint16_t auth_x, uint16_t auth_y, uint32_t ack_seq);
    void record_trail(int x, int y);
    [[nodiscard]] bool is_walkable(int x, int y) const noexcept;
    [[nodiscard]] bool is_in_trail(int x, int y) const noexcept;

    void render_loop();

    ClientConfig config_;
    std::unique_ptr<net::NetClient> network_;
    LocalGameState state_;

    std::atomic<bool> running_{false};
    uint32_t last_snap_seq_ = 0;
    uint32_t move_seq_ = 0;

    // Prediction ring buffer (FIFO of unacknowledged moves)
    std::array<PendingMove, 64> pending_{};
    std::size_t pending_head_ = 0;
    std::size_t pending_count_ = 0;

    // Short visual breadcrumb trail
    std::array<TrailPoint, 8> trail_{};
    std::size_t trail_idx_ = 0;

    // Live RTT percentile tracker (µs)
    core::LatencyStats<128> rtt_stats_us_{};

    std::array<uint8_t, 64> send_buffer_{};
};

} // namespace maze::client
