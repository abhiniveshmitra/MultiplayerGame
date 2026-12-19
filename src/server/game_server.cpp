#include "game_server.h"
#include <iostream>
#include <chrono>
#include <thread>
#include <algorithm>
#include <cstring>
#include <memory>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace maze::server {

GameServer::GameServer(const GameConfig& config)
    : config_(config), rng_(config.maze_seed ? config.maze_seed : std::random_device{}()) {

    // Generate maze
    maze_width_ = config_.maze_size;
    maze_height_ = config_.maze_size;
    maze_data_ = MazeGenerator::generate(maze_width_, maze_height_,
                                          config.maze_seed ? config.maze_seed : std::random_device{}());

    // Recalculate actual dimensions (generate may adjust for odd)
    if (maze_width_ % 2 == 0) maze_width_++;
    if (maze_height_ % 2 == 0) maze_height_++;

    // Initialize player slots
    for (auto& slot : players_) {
        slot.clear();
    }

    // Spawn initial treasure
    spawn_treasure();

    // Create network server
    network_ = std::make_unique<net::NetServer>(config_.port);

    std::cout << "[GAME] Server created. Maze: " << maze_width_ << "x" << maze_height_
              << ", Tick rate: " << config_.tick_rate << " Hz"
              << ", Duration: " << config_.game_duration << "s" << std::endl;
}

GameServer::~GameServer() {
    stop();
}

void GameServer::run() {
    running_ = true;
    game_start_us_ = core::HighResClock::now_us();

    // Start network thread
    network_->start();

    std::cout << "[GAME] Server running. Waiting for players..." << std::endl;

    // Run game loop on this thread (main thread = game thread)
    game_loop();
}

void GameServer::stop() {
    running_ = false;
    if (network_) {
        network_->stop();
    }
}

void GameServer::game_loop() {
    const auto tick_duration = std::chrono::microseconds(1'000'000 / config_.tick_rate);
    auto next_tick = std::chrono::steady_clock::now();

    while (running_.load(std::memory_order_relaxed)) {

        // 1. Drain command queue (lock-free)
        process_commands();

        // 2. Check inactivity
        if (tick_ % static_cast<uint32_t>(config_.tick_rate) == 0) {
            // Once per second
            check_inactivity();
        }

        // 3. Check game duration
        uint64_t elapsed_us = core::HighResClock::now_us() - game_start_us_;
        uint64_t duration_us = static_cast<uint64_t>(config_.game_duration) * 1'000'000ULL;
        if (elapsed_us >= duration_us) {
            end_game();
            break;
        }

        // 4. Broadcast state snapshot to all clients
        broadcast_state();

        tick_++;

        // 5. Sleep until next tick — busy-wait for the last microseconds (HFT style)
        next_tick += tick_duration;
        auto now = std::chrono::steady_clock::now();

        if (next_tick > now) {
            auto sleep_time = next_tick - now;
            // Sleep for most of the remaining time, then spin for precision
            if (sleep_time > std::chrono::microseconds(500)) {
                std::this_thread::sleep_for(sleep_time - std::chrono::microseconds(200));
            }
            // Spin-wait for remaining time (sub-microsecond precision)
            while (std::chrono::steady_clock::now() < next_tick) {
                #if defined(__x86_64__) || defined(_M_X64)
                    _mm_pause();
                #elif defined(__aarch64__)
                    asm volatile("yield");
                #elif defined(_M_ARM64)
                    __yield();
                #endif
            }
        } else {
            // We're behind — skip to catch up
            next_tick = std::chrono::steady_clock::now();
        }
    }

    std::cout << "[GAME] Game loop ended at tick " << tick_ << std::endl;
}

void GameServer::process_commands() {
    // Drain ALL pending commands this tick — no lock!
    std::optional<net::NetCommand> cmd;
    int commands_processed = 0;

    while ((cmd = network_->poll_command()).has_value()) {
        switch (cmd->type) {
            case proto::MsgType::Join:
                process_join(*cmd);
                break;
            case proto::MsgType::Move:
                process_move(*cmd);
                break;
            case proto::MsgType::Kick:
                // Peer disconnected
                process_disconnect(*cmd);
                break;
            default:
                break;
        }
        commands_processed++;

        // Safety: don't process more than 256 commands per tick
        if (commands_processed >= 256) break;
    }
}

void GameServer::process_join(const net::NetCommand& cmd) {
    int slot = find_free_slot();
    if (slot < 0) {
        // Server full — send kick
        proto::KickMsg kick;
        kick.set_reason("Server is full");
        auto len = proto::serialize(send_buffer_.data(), proto::MsgType::Kick, kick);
        network_->send_to(cmd.peer_id, send_buffer_.data(), len, true);
        network_->disconnect_peer(cmd.peer_id);
        return;
    }

    auto [sx, sy] = find_spawn_position();

    PlayerSlot& p = players_[slot];
    p.active = true;
    p.id = next_player_id_++;
    p.x = static_cast<uint16_t>(sx);
    p.y = static_cast<uint16_t>(sy);
    p.score = 0;
    p.peer_id = cmd.peer_id;
    p.last_activity_us = core::HighResClock::now_us();
    p.last_seq = 0;

    // Copy username
    std::string name = cmd.join().get_name();
    std::size_t name_len = std::min(name.size(), sizeof(p.name) - 1);
    std::memcpy(p.name, name.c_str(), name_len);
    p.name[name_len] = '\0';

    peer_to_slot_[cmd.peer_id] = slot;
    active_player_count_++;

    std::cout << "[GAME] Player '" << p.name << "' (ID " << p.id << ") joined at ("
              << p.x << "," << p.y << ")" << std::endl;

    // Send welcome message with maze data
    broadcast_welcome(slot);
}

void GameServer::broadcast_welcome(int slot_idx) {
    const PlayerSlot& p = players_[slot_idx];

    proto::WelcomeMsg welcome;
    welcome.player_id = p.id;
    welcome.start_x = p.x;
    welcome.start_y = p.y;
    welcome.maze_width = static_cast<uint16_t>(maze_width_);
    welcome.maze_height = static_cast<uint16_t>(maze_height_);
    welcome.treasure_x = treasure_x_;
    welcome.treasure_y = treasure_y_;

    uint64_t elapsed_us = core::HighResClock::now_us() - game_start_us_;
    int remaining = config_.game_duration - static_cast<int>(elapsed_us / 1'000'000ULL);
    welcome.game_duration_secs = static_cast<uint16_t>(std::max(0, remaining));

    // Serialize welcome + maze data
    auto len = proto::serialize_with_tail(
        send_buffer_.data(), proto::MsgType::Welcome,
        &welcome, sizeof(welcome),
        maze_data_.data(), maze_data_.size()
    );

    network_->send_to(p.peer_id, send_buffer_.data(), len, true);
}

void GameServer::process_move(const net::NetCommand& cmd) {
    int slot = find_player_by_peer(cmd.peer_id);
    if (slot < 0) return;

    PlayerSlot& p = players_[slot];

    // Reject out-of-order moves (anti-cheat / ordering)
    if (cmd.move().sequence <= p.last_seq && p.last_seq > 0) {
        return;  // Stale move — drop
    }
    p.last_seq = cmd.move().sequence;
    p.last_activity_us = core::HighResClock::now_us();

    int nx = p.x, ny = p.y;
    switch (cmd.move().direction) {
        case proto::Dir::Up:    ny--; break;
        case proto::Dir::Down:  ny++; break;
        case proto::Dir::Left:  nx--; break;
        case proto::Dir::Right: nx++; break;
        default: return;
    }

    if (is_walkable(nx, ny)) {
        p.x = static_cast<uint16_t>(nx);
        p.y = static_cast<uint16_t>(ny);

        // Check treasure collision
        check_treasure_collision(slot);
    }
}

void GameServer::process_disconnect(const net::NetCommand& cmd) {
    int slot = find_player_by_peer(cmd.peer_id);
    if (slot < 0) return;

    std::cout << "[GAME] Player '" << players_[slot].name << "' disconnected" << std::endl;

    players_[slot].clear();
    peer_to_slot_.erase(cmd.peer_id);
    active_player_count_--;
}

void GameServer::check_treasure_collision(int slot_idx) {
    PlayerSlot& p = players_[slot_idx];
    if (p.x == treasure_x_ && p.y == treasure_y_) {
        p.score++;
        std::cout << "[GAME] '" << p.name << "' collected treasure! Score: " << p.score << std::endl;
        spawn_treasure();
    }
}

void GameServer::spawn_treasure() {
    // Find a random walkable position
    std::uniform_int_distribution<int> dist_x(1, maze_width_ - 2);
    std::uniform_int_distribution<int> dist_y(1, maze_height_ - 2);

    for (int attempt = 0; attempt < 1000; ++attempt) {
        int tx = dist_x(rng_);
        int ty = dist_y(rng_);
        if (is_walkable(tx, ty)) {
            treasure_x_ = static_cast<uint16_t>(tx);
            treasure_y_ = static_cast<uint16_t>(ty);
            return;
        }
    }

    // Fallback: just pick (1, 1) which is always walkable in our mazes
    treasure_x_ = 1;
    treasure_y_ = 1;
}

void GameServer::broadcast_state() {
    // Build state snapshot — one per tick, broadcast to all
    proto::StateSnapHeader snap;
    snap.tick = tick_;
    snap.server_ts_us = core::HighResClock::now_us();
    snap.treasure_x = treasure_x_;
    snap.treasure_y = treasure_y_;

    uint64_t elapsed_us = core::HighResClock::now_us() - game_start_us_;
    int remaining = config_.game_duration - static_cast<int>(elapsed_us / 1'000'000ULL);
    snap.time_remaining_secs = static_cast<uint16_t>(std::max(0, remaining));

    // Collect active players
    proto::PlayerState player_states[MAX_PLAYERS];
    int count = 0;
    for (const auto& slot : players_) {
        if (!slot.active) continue;
        auto& ps = player_states[count];
        ps.id = slot.id;
        ps.x = slot.x;
        ps.y = slot.y;
        ps.score = slot.score;
        std::memcpy(ps.name, slot.name, sizeof(ps.name));
        count++;
    }
    snap.player_count = static_cast<uint16_t>(count);

    // Serialize
    auto len = proto::serialize_with_tail(
        send_buffer_.data(), proto::MsgType::StateSnap,
        &snap, sizeof(snap),
        player_states, count * sizeof(proto::PlayerState)
    );

    network_->broadcast(send_buffer_.data(), len, false);  // Unreliable for speed
}

void GameServer::check_inactivity() {
    uint64_t now = core::HighResClock::now_us();
    constexpr uint64_t TIMEOUT_US = 30'000'000; // 30 seconds

    for (int i = 0; i < MAX_PLAYERS; ++i) {
        if (!players_[i].active) continue;
        if (now - players_[i].last_activity_us > TIMEOUT_US) {
            std::cout << "[GAME] Kicking '" << players_[i].name << "' for inactivity" << std::endl;

            proto::KickMsg kick;
            kick.set_reason("Inactivity timeout");
            auto len = proto::serialize(send_buffer_.data(), proto::MsgType::Kick, kick);
            network_->send_to(players_[i].peer_id, send_buffer_.data(), len, true);
            network_->disconnect_peer(players_[i].peer_id);

            peer_to_slot_.erase(players_[i].peer_id);
            players_[i].clear();
            active_player_count_--;
        }
    }
}

void GameServer::end_game() {
    // Find winner
    int best_slot = -1;
    uint16_t best_score = 0;
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        if (players_[i].active && players_[i].score >= best_score) {
            best_score = players_[i].score;
            best_slot = i;
        }
    }

    proto::GameOverMsg gameover;
    if (best_slot >= 0) {
        gameover.winner_id = players_[best_slot].id;
        gameover.winner_score = best_score;
        std::memcpy(gameover.winner_name, players_[best_slot].name, sizeof(gameover.winner_name));
    } else {
        gameover.winner_id = 0;
        gameover.winner_score = 0;
        std::memset(gameover.winner_name, 0, sizeof(gameover.winner_name));
    }

    auto len = proto::serialize(send_buffer_.data(), proto::MsgType::GameOver, gameover);
    network_->broadcast(send_buffer_.data(), len, true);

    std::cout << "[GAME] Game over! Winner: "
              << (best_slot >= 0 ? players_[best_slot].name : "Nobody")
              << " with score " << best_score << std::endl;

    running_ = false;
}

bool GameServer::is_walkable(int x, int y) const {
    if (x < 0 || x >= maze_width_ || y < 0 || y >= maze_height_) return false;
    return maze_data_[y * maze_width_ + x] == 0;
}

int GameServer::find_player_by_peer(uint32_t peer_id) const {
    auto it = peer_to_slot_.find(peer_id);
    return (it != peer_to_slot_.end()) ? it->second : -1;
}

int GameServer::find_free_slot() const {
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        if (!players_[i].active) return i;
    }
    return -1;
}

std::pair<int, int> GameServer::find_spawn_position() {
    std::uniform_int_distribution<int> dist_x(1, maze_width_ - 2);
    std::uniform_int_distribution<int> dist_y(1, maze_height_ - 2);

    for (int attempt = 0; attempt < 1000; ++attempt) {
        int x = dist_x(rng_);
        int y = dist_y(rng_);
        if (is_walkable(x, y)) {
            return {x, y};
        }
    }
    return {1, 1};
}

} // namespace maze::server
