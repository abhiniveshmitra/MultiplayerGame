#pragma once
// ============================================================================
// Game Server — Zero-Alloc Fixed-Timestep Simulation + Telemetry
// ============================================================================
// - Flat cache-friendly player & peer-to-slot arrays (no unordered_map)
// - Zero heap allocations and zero stdout flushes on the simulation tick loop
// - Echoes last_ack_seq + last_client_ts_us for client prediction & RTT
// - Measures tick processing latency with LatencyStats<1024>
// - Optional built-in AI bots (--bots N) for instant solo/load testing
// ============================================================================

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "core/clock.h"
#include "core/latency_stats.h"
#include "core/protocol.h"
#include "net/net_server.h"
#include "server/maze_generator.h"

namespace maze::server {

constexpr int MAX_PLAYERS = static_cast<int>(proto::MAX_PLAYERS);
constexpr int DEFAULT_MAZE_SIZE = 21;
constexpr int DEFAULT_TICK_RATE = 64;
constexpr int DEFAULT_GAME_DURATION = 120;

struct PlayerSlot {
    bool active = false;
    bool is_bot = false;
    uint16_t id = 0;
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t score = 0;
    uint16_t peer_slot = 0;
    uint32_t session_id = 0;
    uint32_t last_seq = 0;
    uint64_t last_client_ts_us = 0;
    uint64_t last_activity_us = 0;
    uint64_t bot_next_move_us = 0;
    proto::Dir bot_last_dir = proto::Dir::None;
    char name[16]{};

    void clear() noexcept {
        active = false;
        is_bot = false;
        id = 0;
        x = 0;
        y = 0;
        score = 0;
        peer_slot = 0;
        session_id = 0;
        last_seq = 0;
        last_client_ts_us = 0;
        last_activity_us = 0;
        bot_next_move_us = 0;
        bot_last_dir = proto::Dir::None;
        std::memset(name, 0, sizeof(name));
    }
};

struct GameConfig {
    uint16_t port = 8080;
    int maze_size = DEFAULT_MAZE_SIZE;
    int tick_rate = DEFAULT_TICK_RATE;
    int game_duration = DEFAULT_GAME_DURATION;
    uint32_t maze_seed = 0;
    int bot_count = 0;
    bool busy_poll = false;
};

class GameServer {
public:
    explicit GameServer(const GameConfig& config);
    ~GameServer();

    GameServer(const GameServer&) = delete;
    GameServer& operator=(const GameServer&) = delete;

    void run();
    void request_stop() noexcept { running_.store(false, std::memory_order_release); }
    void stop() noexcept;

private:
    void game_loop();
    void process_commands();
    void process_join(const net::NetCommand& cmd);
    void process_move(const net::NetCommand& cmd);
    void process_disconnect(const net::NetCommand& cmd);
    void spawn_bots();
    void update_bots(uint64_t now_us);
    void step_bot(PlayerSlot& bot, uint64_t now_us);
    void publish_state(uint16_t tick_proc_us);
    void check_treasure_collision(PlayerSlot& p);
    void spawn_treasure(std::size_t idx);
    void check_inactivity(uint64_t now_us);
    void end_game();
    void print_summary(int best_slot, uint16_t best_score) const;

    [[nodiscard]] bool is_walkable(int x, int y) const noexcept;
    [[nodiscard]] bool is_occupied_by_treasure(int x, int y, std::size_t ignore_idx) const noexcept;
    [[nodiscard]] bool is_occupied_by_player(int x, int y) const noexcept;
    [[nodiscard]] int find_free_slot() const noexcept;
    std::pair<int, int> find_spawn_position();

    GameConfig config_;
    std::unique_ptr<net::NetServer> network_;

    // Flat cache-friendly simulation tables (zero hashing on hot path)
    std::array<PlayerSlot, MAX_PLAYERS> players_{};
    std::array<int, MAX_PLAYERS> peer_to_slot_{};
    std::array<proto::TreasureState, proto::MAX_TREASURES> treasures_{};
    int active_player_count_ = 0;
    uint16_t next_player_id_ = 1;

    // Maze (immutable after constructor)
    std::vector<uint8_t> maze_data_;
    int maze_width_ = 0;
    int maze_height_ = 0;

    // Timing & telemetry
    uint32_t tick_ = 0;
    uint64_t game_start_us_ = 0;
    std::atomic<bool> running_{false};
    core::LatencyStats<1024> tick_stats_ns_{};
    uint64_t missed_ticks_ = 0;

    std::mt19937 rng_;
};

} // namespace maze::server
