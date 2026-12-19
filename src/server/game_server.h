#pragma once
// ============================================================================
// Game Server — Real-Time Driver Wrapping Pure Deterministic GameSim
// ============================================================================

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "core/clock.h"
#include "core/hdr_histogram.h"
#include "core/journal.h"
#include "net/net_server.h"
#include "server/game_sim.h"

namespace maze::server {

struct GameConfig {
    uint16_t port = 8080;
    int maze_size = DEFAULT_MAZE_SIZE;
    int tick_rate = DEFAULT_TICK_RATE;
    int game_duration = DEFAULT_GAME_DURATION;
    uint32_t maze_seed = 0;
    int bot_count = 0;
    bool busy_poll = false;
    int socket_buf_kb = 1024;
    std::string record_path;
};

class GameServer {
public:
    explicit GameServer(const GameConfig& config);
    ~GameServer();

    GameServer(const GameServer&) = delete;
    GameServer& operator=(const GameServer&) = delete;

    void run();
    void start_async();
    void request_stop() noexcept { running_.store(false, std::memory_order_release); }
    void stop() noexcept;

    [[nodiscard]] uint16_t bound_port() const noexcept { return network_->bound_port(); }
    [[nodiscard]] bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] uint32_t current_tick() const noexcept { return sim_.tick(); }
    [[nodiscard]] uint32_t state_hash() const noexcept { return sim_.state_hash(); }

private:
    void game_loop();
    void process_commands();
    void publish_state(uint16_t tick_proc_us);
    void end_game();
    void print_summary(const WinnerInfo& winner) const;

    GameConfig config_;
    core::EventJournalWriter journal_;
    GameSim sim_;
    std::unique_ptr<net::NetServer> network_;

    std::atomic<bool> running_{false};
    std::thread game_thread_;
    core::HDRHistogram tick_hist_ns_{};
    uint64_t missed_ticks_ = 0;
};

} // namespace maze::server
