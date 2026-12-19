#pragma once
// ============================================================================
// Game Client — FTXUI Terminal Renderer + Networking
// ============================================================================
// Renders the maze, players, treasure, scoreboard, and latency HUD.
// Uses SPSC queue for zero-contention state consumption from network thread.
// ============================================================================

#include <string>
#include <vector>
#include <atomic>
#include <cstdint>
#include <array>
#include <memory>
#include <mutex>

#include "core/protocol.h"
#include "core/clock.h"
#include "net/net_client.h"

namespace maze::client {

struct ClientConfig {
    std::string server_ip = "127.0.0.1";
    uint16_t port = 8080;
    std::string player_name = "Player";
};

/// Local copy of game state, updated from network snapshots.
struct LocalGameState {
    // Player data
    struct PlayerInfo {
        uint16_t id = 0;
        uint16_t x = 0;
        uint16_t y = 0;
        uint16_t score = 0;
        char name[16] = {};
        bool active = false;
    };

    std::array<PlayerInfo, 32> players;
    int player_count = 0;

    // Our player
    uint16_t my_id = 0;
    uint16_t my_x = 0;
    uint16_t my_y = 0;
    uint16_t my_score = 0;

    // Treasure
    uint16_t treasure_x = 0;
    uint16_t treasure_y = 0;

    // Maze
    std::vector<uint8_t> maze_data;
    int maze_width = 0;
    int maze_height = 0;

    // Timing
    uint32_t server_tick = 0;
    uint16_t time_remaining = 0;

    // Latency
    uint64_t last_rtt_us = 0;
    uint64_t avg_rtt_us = 0;
    uint64_t min_rtt_us = UINT64_MAX;
    uint64_t max_rtt_us = 0;
    int rtt_samples = 0;

    // Game state
    bool connected = false;
    bool game_over = false;
    char winner_name[16] = {};
    uint16_t winner_score = 0;
};

class GameClient {
public:
    explicit GameClient(const ClientConfig& config);
    ~GameClient();

    GameClient(const GameClient&) = delete;
    GameClient& operator=(const GameClient&) = delete;

    /// Run the client (blocks until quit).
    void run();

private:
    void send_join();
    void send_move(proto::Dir dir);
    void process_events();
    void handle_welcome(const uint8_t* data, std::size_t len);
    void handle_state_snapshot(const uint8_t* data, std::size_t len);
    void handle_game_over(const uint8_t* data, std::size_t len);
    void handle_kick(const uint8_t* data, std::size_t len);

    void render_loop();

    ClientConfig config_;
    std::unique_ptr<net::NetClient> network_;
    LocalGameState state_;
    std::mutex state_mutex_;  // Only for render thread reading state

    std::atomic<bool> running_{false};
    uint32_t move_seq_ = 0;

    // Send buffer (pre-allocated)
    std::array<uint8_t, 2048> send_buffer_;
};

} // namespace maze::client
