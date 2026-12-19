#pragma once
// ============================================================================
// Game Server — Fixed-timestep, lock-free game loop
// ============================================================================
// Drains the MPSC command queue each tick, updates game state in flat arrays,
// and publishes snapshots via the network layer.
// ============================================================================

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <random>
#include <unordered_map>

#include "core/protocol.h"
#include "core/clock.h"
#include "net/net_server.h"
#include "server/maze_generator.h"

namespace maze::server {

constexpr int MAX_PLAYERS = 32;
constexpr int DEFAULT_MAZE_SIZE = 21;
constexpr int DEFAULT_TICK_RATE = 64;
constexpr int DEFAULT_GAME_DURATION = 120; // seconds

struct PlayerSlot {
    bool active = false;
    uint16_t id = 0;
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t score = 0;
    uint32_t peer_id = 0;
    char name[16] = {};
    uint64_t last_activity_us = 0;
    uint32_t last_seq = 0;  // Last processed move sequence number

    void clear() {
        active = false;
        id = 0; x = 0; y = 0; score = 0; peer_id = 0;
        std::memset(name, 0, sizeof(name));
        last_activity_us = 0;
        last_seq = 0;
    }
};

struct GameConfig {
    uint16_t port = 8080;
    int maze_size = DEFAULT_MAZE_SIZE;
    int tick_rate = DEFAULT_TICK_RATE;
    int game_duration = DEFAULT_GAME_DURATION;
    uint32_t maze_seed = 0;  // 0 = random
};

class GameServer {
public:
    explicit GameServer(const GameConfig& config);
    ~GameServer();

    GameServer(const GameServer&) = delete;
    GameServer& operator=(const GameServer&) = delete;

    /// Run the game server (blocks until game is over).
    void run();

    /// Stop the game server.
    void stop();

private:
    void game_loop();
    void process_commands();
    void process_join(const net::NetCommand& cmd);
    void process_move(const net::NetCommand& cmd);
    void process_disconnect(const net::NetCommand& cmd);
    void broadcast_state();
    void broadcast_welcome(int slot_idx);
    void check_treasure_collision(int slot_idx);
    void spawn_treasure();
    void check_inactivity();
    void end_game();

    bool is_walkable(int x, int y) const;
    int find_player_by_peer(uint32_t peer_id) const;
    int find_free_slot() const;
    std::pair<int, int> find_spawn_position();

    // Configuration
    GameConfig config_;

    // Networking
    std::unique_ptr<net::NetServer> network_;

    // Game state — flat array, cache-friendly
    std::array<PlayerSlot, MAX_PLAYERS> players_;
    int active_player_count_ = 0;
    uint16_t next_player_id_ = 1;

    // Maze
    std::vector<uint8_t> maze_data_;
    int maze_width_ = 0;
    int maze_height_ = 0;

    // Treasure
    uint16_t treasure_x_ = 0;
    uint16_t treasure_y_ = 0;

    // Timing
    uint32_t tick_ = 0;
    uint64_t game_start_us_ = 0;
    std::atomic<bool> running_{false};

    // RNG
    std::mt19937 rng_;

    // Peer-to-slot mapping for fast lookup
    std::unordered_map<uint32_t, int> peer_to_slot_;

    // Serialization buffer (pre-allocated, reused each tick)
    std::array<uint8_t, 4096> send_buffer_;
};

} // namespace maze::server
