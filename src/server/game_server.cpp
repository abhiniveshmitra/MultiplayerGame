#include "game_server.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <thread>

#include "core/cpu_hint.h"

namespace maze::server {

GameServer::GameServer(const GameConfig& config)
    : config_(config),
      rng_(config.maze_seed ? config.maze_seed : std::random_device{}()) {
    // Clamp configuration into safe bounds
    config_.maze_size = std::clamp(config_.maze_size, 9, static_cast<int>(proto::MAX_MAZE_SIZE));
    if (config_.maze_size % 2 == 0) ++config_.maze_size;
    config_.tick_rate = std::clamp(config_.tick_rate, 10, 240);
    config_.game_duration = std::clamp(config_.game_duration, 5, 3600);
    config_.bot_count = std::clamp(config_.bot_count, 0, MAX_PLAYERS - 1);

    maze_width_ = config_.maze_size;
    maze_height_ = config_.maze_size;
    const uint32_t seed = config_.maze_seed ? config_.maze_seed : rng_();
    maze_data_ = MazeGenerator::generate(maze_width_, maze_height_, seed, 0.35);

    for (auto& slot : players_) {
        slot.clear();
    }
    peer_to_slot_.fill(-1);

    for (std::size_t i = 0; i < proto::MAX_TREASURES; ++i) {
        treasures_[i].kind = (i == 0)
            ? static_cast<uint8_t>(proto::TreasureKind::Gold)
            : static_cast<uint8_t>(proto::TreasureKind::Gem);
        treasures_[i].value = (i == 0) ? 3 : 1;
        spawn_treasure(i);
    }

    spawn_bots();

    network_ = std::make_unique<net::NetServer>(config_.port, config_.busy_poll);
    network_->set_maze_bytes(maze_data_.data(), maze_data_.size());

    std::cout << "[GAME] Maze " << maze_width_ << "x" << maze_height_
              << " (braided loops) | Tick: " << config_.tick_rate << " Hz"
              << " | Duration: " << config_.game_duration << "s"
              << " | Bots: " << config_.bot_count << '\n';
}

GameServer::~GameServer() {
    stop();
}

void GameServer::run() {
    running_.store(true, std::memory_order_release);
    game_start_us_ = core::HighResClock::now_us();
    network_->start();

    std::cout << "[GAME] Server running. Press Ctrl+C to stop early.\n" << std::flush;
    game_loop();
}

void GameServer::stop() noexcept {
    running_.store(false, std::memory_order_release);
    if (network_) {
        network_->stop();
    }
}

void GameServer::game_loop() {
    const uint64_t tick_ns = 1'000'000'000ULL / static_cast<uint64_t>(config_.tick_rate);
    const uint64_t duration_us = static_cast<uint64_t>(config_.game_duration) * 1'000'000ULL;
    const uint64_t spin_margin_ns = config_.busy_poll ? tick_ns : 400'000ULL;
    uint64_t next_tick_ns = core::HighResClock::now_ns();
    uint16_t last_proc_us = 0;

    while (running_.load(std::memory_order_relaxed)) {
        const uint64_t tick_start_ns = core::HighResClock::now_ns();
        const uint64_t now_us = tick_start_ns / 1000ULL;

        process_commands();
        update_bots(now_us);

        if ((tick_ % static_cast<uint32_t>(config_.tick_rate)) == 0) {
            check_inactivity(now_us);
        }

        if (now_us >= game_start_us_ && (now_us - game_start_us_) >= duration_us) {
            break;
        }

        publish_state(last_proc_us);
        ++tick_;

        const uint64_t proc_ns = core::HighResClock::now_ns() - tick_start_ns;
        tick_stats_ns_.record(proc_ns);
        last_proc_us = static_cast<uint16_t>(
            std::min<uint64_t>(proc_ns / 1000ULL, std::numeric_limits<uint16_t>::max()));

        next_tick_ns += tick_ns;
        const uint64_t after_ns = core::HighResClock::now_ns();
        if (next_tick_ns > after_ns) {
            const uint64_t remaining_ns = next_tick_ns - after_ns;
            if (!config_.busy_poll && remaining_ns > spin_margin_ns) {
                const uint64_t sleep_us = (remaining_ns - spin_margin_ns) / 1000ULL;
                if (sleep_us > 1000ULL) {
                    std::this_thread::sleep_for(std::chrono::microseconds(sleep_us));
                }
            }
            while (core::HighResClock::now_ns() < next_tick_ns) {
                core::cpu_pause();
            }
        } else {
            ++missed_ticks_;
            next_tick_ns = after_ns;
        }
    }

    end_game();
}

void GameServer::process_commands() {
    net::NetCommand cmd;
    int processed = 0;

    while (processed < 256 && network_->poll_command(cmd)) {
        switch (cmd.kind) {
            case net::NetCommand::Kind::Join:
                process_join(cmd);
                break;
            case net::NetCommand::Kind::Move:
                process_move(cmd);
                break;
            case net::NetCommand::Kind::Disconnect:
                process_disconnect(cmd);
                break;
        }
        ++processed;
    }
}

void GameServer::process_join(const net::NetCommand& cmd) {
    if (cmd.slot >= MAX_PLAYERS) return;

    // Ignore duplicate join from an already-bound session
    const int existing = peer_to_slot_[cmd.slot];
    if (existing >= 0 && players_[existing].session_id == cmd.session_id) {
        return;
    }

    const int slot = find_free_slot();
    if (slot < 0) {
        proto::KickMsg kick;
        kick.set_reason("Server is full");
        network_->send_kick(cmd.slot, cmd.session_id, kick);
        return;
    }

    const auto [sx, sy] = find_spawn_position();
    PlayerSlot& p = players_[slot];
    p.clear();
    p.active = true;
    p.is_bot = false;
    p.id = next_player_id_++;
    p.x = static_cast<uint16_t>(sx);
    p.y = static_cast<uint16_t>(sy);
    p.peer_slot = cmd.slot;
    p.session_id = cmd.session_id;
    p.last_activity_us = core::HighResClock::now_us();

    const std::string name = cmd.join().get_name();
    const std::size_t name_len = std::min(name.size(), sizeof(p.name) - 1);
    if (name_len > 0) {
        std::memcpy(p.name, name.data(), name_len);
    }
    p.name[name_len] = '\0';

    peer_to_slot_[cmd.slot] = slot;
    ++active_player_count_;

    proto::WelcomeMsg welcome;
    welcome.player_id = p.id;
    welcome.start_x = p.x;
    welcome.start_y = p.y;
    welcome.maze_width = static_cast<uint16_t>(maze_width_);
    welcome.maze_height = static_cast<uint16_t>(maze_height_);
    const uint64_t elapsed_us = core::HighResClock::now_us() - game_start_us_;
    const int remaining = config_.game_duration - static_cast<int>(elapsed_us / 1'000'000ULL);
    welcome.game_duration_secs = static_cast<uint16_t>(std::max(0, remaining));
    welcome.server_tick_rate = static_cast<uint16_t>(config_.tick_rate);
    welcome.treasure_count = static_cast<uint8_t>(proto::MAX_TREASURES);
    welcome.protocol_version = proto::PROTOCOL_VERSION;

    network_->send_welcome(cmd.slot, cmd.session_id, welcome);
}

void GameServer::process_move(const net::NetCommand& cmd) {
    if (cmd.slot >= MAX_PLAYERS) return;
    const int idx = peer_to_slot_[cmd.slot];
    if (idx < 0) return;

    PlayerSlot& p = players_[idx];
    if (!p.active || p.session_id != cmd.session_id) return;

    const auto& move = cmd.move();
    if (move.sequence == 0 || (p.last_seq > 0 && move.sequence <= p.last_seq)) {
        return;
    }

    p.last_seq = move.sequence;
    p.last_client_ts_us = move.client_ts_us;
    p.last_activity_us = core::HighResClock::now_us();

    int nx = p.x;
    int ny = p.y;
    switch (move.direction) {
        case proto::Dir::Up:    --ny; break;
        case proto::Dir::Down:  ++ny; break;
        case proto::Dir::Left:  --nx; break;
        case proto::Dir::Right: ++nx; break;
        default: return;
    }

    if (is_walkable(nx, ny)) {
        p.x = static_cast<uint16_t>(nx);
        p.y = static_cast<uint16_t>(ny);
        check_treasure_collision(p);
    }
}

void GameServer::process_disconnect(const net::NetCommand& cmd) {
    if (cmd.slot >= MAX_PLAYERS) return;
    const int idx = peer_to_slot_[cmd.slot];
    if (idx < 0) return;
    if (players_[idx].session_id != cmd.session_id) return;

    players_[idx].clear();
    peer_to_slot_[cmd.slot] = -1;
    --active_player_count_;
}

void GameServer::spawn_bots() {
    static constexpr const char* BOT_NAMES[] = {
        "Bot-Alpha", "Bot-Beta", "Bot-Gamma", "Bot-Delta",
        "Bot-Vega", "Bot-Orion", "Bot-Nova", "Bot-Echo"
    };
    const uint64_t now_us = core::HighResClock::now_us();
    std::uniform_int_distribution<uint64_t> start_jitter(150'000, 450'000);

    for (int i = 0; i < config_.bot_count; ++i) {
        const int slot = find_free_slot();
        if (slot < 0) break;

        const auto [sx, sy] = find_spawn_position();
        PlayerSlot& b = players_[slot];
        b.clear();
        b.active = true;
        b.is_bot = true;
        b.id = next_player_id_++;
        b.x = static_cast<uint16_t>(sx);
        b.y = static_cast<uint16_t>(sy);
        b.last_activity_us = now_us;
        b.bot_next_move_us = now_us + start_jitter(rng_);

        if (i < 8) {
            std::snprintf(b.name, sizeof(b.name), "%s", BOT_NAMES[i]);
        } else {
            std::snprintf(b.name, sizeof(b.name), "Bot-%d", i + 1);
        }
        ++active_player_count_;
    }
}

void GameServer::update_bots(uint64_t now_us) {
    if (config_.bot_count == 0) return;
    for (auto& p : players_) {
        if (!p.active || !p.is_bot) continue;
        if (now_us >= p.bot_next_move_us) {
            step_bot(p, now_us);
        }
    }
}

void GameServer::step_bot(PlayerSlot& bot, uint64_t now_us) {
    constexpr std::array<proto::Dir, 4> DIRS = {
        proto::Dir::Up, proto::Dir::Down, proto::Dir::Left, proto::Dir::Right
    };
    constexpr int DX[] = {0, 0, -1, 1};
    constexpr int DY[] = {-1, 1, 0, 0};
    constexpr proto::Dir OPP[] = {
        proto::Dir::Down, proto::Dir::Up, proto::Dir::Right, proto::Dir::Left
    };

    // Pick closest treasure (gold weighted slightly closer so bots contest it)
    int target_x = treasures_[0].x;
    int target_y = treasures_[0].y;
    int best_metric = std::numeric_limits<int>::max();
    for (const auto& t : treasures_) {
        const int dist = std::abs(static_cast<int>(bot.x) - t.x) +
                         std::abs(static_cast<int>(bot.y) - t.y);
        const int weighted = (t.kind == static_cast<uint8_t>(proto::TreasureKind::Gold))
            ? (dist - 3) : dist;
        if (weighted < best_metric) {
            best_metric = weighted;
            target_x = t.x;
            target_y = t.y;
        }
    }

    int best_dir = -1;
    int best_score = std::numeric_limits<int>::max();
    std::uniform_int_distribution<int> jitter(0, 2);

    for (int d = 0; d < 4; ++d) {
        const int nx = bot.x + DX[d];
        const int ny = bot.y + DY[d];
        if (!is_walkable(nx, ny)) continue;

        int score = std::abs(nx - target_x) + std::abs(ny - target_y) + jitter(rng_);
        if (bot.bot_last_dir == OPP[d]) {
            score += 4;  // Discourage immediate backtracking
        }
        if (score < best_score) {
            best_score = score;
            best_dir = d;
        }
    }

    if (best_dir >= 0) {
        bot.x = static_cast<uint16_t>(bot.x + DX[best_dir]);
        bot.y = static_cast<uint16_t>(bot.y + DY[best_dir]);
        bot.bot_last_dir = DIRS[best_dir];
        check_treasure_collision(bot);
    }

    std::uniform_int_distribution<uint64_t> step_delay(180'000, 320'000);
    bot.bot_next_move_us = now_us + step_delay(rng_);
}

void GameServer::check_treasure_collision(PlayerSlot& p) {
    for (std::size_t i = 0; i < proto::MAX_TREASURES; ++i) {
        if (p.x == treasures_[i].x && p.y == treasures_[i].y) {
            p.score = static_cast<uint16_t>(p.score + treasures_[i].value);
            spawn_treasure(i);
        }
    }
}

void GameServer::spawn_treasure(std::size_t idx) {
    std::uniform_int_distribution<int> dist_x(1, maze_width_ - 2);
    std::uniform_int_distribution<int> dist_y(1, maze_height_ - 2);

    for (int attempt = 0; attempt < 1000; ++attempt) {
        const int tx = dist_x(rng_);
        const int ty = dist_y(rng_);
        if (is_walkable(tx, ty) &&
            !is_occupied_by_treasure(tx, ty, idx) &&
            !is_occupied_by_player(tx, ty)) {
            treasures_[idx].x = static_cast<uint16_t>(tx);
            treasures_[idx].y = static_cast<uint16_t>(ty);
            return;
        }
    }

    // Fallback scan for any open cell
    for (int y = 1; y < maze_height_ - 1; ++y) {
        for (int x = 1; x < maze_width_ - 1; ++x) {
            if (is_walkable(x, y) && !is_occupied_by_treasure(x, y, idx)) {
                treasures_[idx].x = static_cast<uint16_t>(x);
                treasures_[idx].y = static_cast<uint16_t>(y);
                return;
            }
        }
    }
}

void GameServer::publish_state(uint16_t tick_proc_us) {
    net::WorldSnapshot snap{};
    snap.header.tick = tick_;
    snap.header.server_ts_us = core::HighResClock::now_us();
    snap.header.server_tick_proc_us = tick_proc_us;

    const uint64_t elapsed_us = snap.header.server_ts_us - game_start_us_;
    const int remaining = config_.game_duration - static_cast<int>(elapsed_us / 1'000'000ULL);
    snap.header.time_remaining_secs = static_cast<uint16_t>(std::max(0, remaining));

    for (std::size_t i = 0; i < proto::MAX_TREASURES; ++i) {
        snap.header.treasures[i] = treasures_[i];
    }

    uint16_t count = 0;
    for (const auto& slot : players_) {
        if (!slot.active) continue;
        auto& ps = snap.players[count++];
        ps.id = slot.id;
        ps.x = slot.x;
        ps.y = slot.y;
        ps.score = slot.score;
        ps.last_ack_seq = slot.last_seq;
        ps.last_client_ts_us = slot.last_client_ts_us;
        std::memcpy(ps.name, slot.name, sizeof(ps.name));
    }
    snap.header.player_count = count;

    network_->publish_snapshot(snap);
}

void GameServer::check_inactivity(uint64_t now_us) {
    constexpr uint64_t TIMEOUT_US = 30'000'000ULL;
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        auto& p = players_[i];
        if (!p.active || p.is_bot) continue;
        if (now_us > p.last_activity_us && (now_us - p.last_activity_us) > TIMEOUT_US) {
            proto::KickMsg kick;
            kick.set_reason("Inactivity timeout");
            network_->send_kick(p.peer_slot, p.session_id, kick);
            peer_to_slot_[p.peer_slot] = -1;
            p.clear();
            --active_player_count_;
        }
    }
}

void GameServer::end_game() {
    int best_slot = -1;
    uint16_t best_score = 0;
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        if (players_[i].active &&
            (best_slot < 0 || players_[i].score > best_score)) {
            best_score = players_[i].score;
            best_slot = i;
        }
    }

    proto::GameOverMsg gameover{};
    if (best_slot >= 0) {
        gameover.winner_id = players_[best_slot].id;
        gameover.winner_score = best_score;
        std::memcpy(gameover.winner_name, players_[best_slot].name, sizeof(gameover.winner_name));
    }

    network_->broadcast_game_over(gameover);
    running_.store(false, std::memory_order_release);
    network_->stop();
    print_summary(best_slot, best_score);
}

void GameServer::print_summary(int best_slot, uint16_t best_score) const {
    const auto stats = tick_stats_ns_.summarize();
    std::cout << "\n  +--------------------------------------------+\n"
              << "  |             Match Complete                 |\n"
              << "  +--------------------------------------------+\n"
              << "  | Winner:       " << (best_slot >= 0 ? players_[best_slot].name : "Nobody")
              << " (score " << best_score << ")\n"
              << "  | Ticks Run:    " << tick_ << " (overruns: " << missed_ticks_ << ")\n"
              << "  | Packets I/O:  " << network_->packets_in()
              << " in / " << network_->packets_out() << " out\n"
              << "  | Tick Proc us: p50=" << (stats.p50 / 1000.0)
              << " p99=" << (stats.p99 / 1000.0)
              << " p99.9=" << (stats.p999 / 1000.0)
              << " max=" << (stats.max / 1000.0) << '\n'
              << "  +--------------------------------------------+\n";
}

bool GameServer::is_walkable(int x, int y) const noexcept {
    if (x < 0 || x >= maze_width_ || y < 0 || y >= maze_height_) return false;
    return maze_data_[static_cast<std::size_t>(y * maze_width_ + x)] == WALL_OPEN;
}

bool GameServer::is_occupied_by_treasure(int x, int y, std::size_t ignore_idx) const noexcept {
    for (std::size_t i = 0; i < proto::MAX_TREASURES; ++i) {
        if (i == ignore_idx) continue;
        if (treasures_[i].x == x && treasures_[i].y == y) return true;
    }
    return false;
}

bool GameServer::is_occupied_by_player(int x, int y) const noexcept {
    for (const auto& p : players_) {
        if (p.active && p.x == x && p.y == y) return true;
    }
    return false;
}

int GameServer::find_free_slot() const noexcept {
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        if (!players_[i].active) return i;
    }
    return -1;
}

std::pair<int, int> GameServer::find_spawn_position() {
    std::uniform_int_distribution<int> dist_x(1, maze_width_ - 2);
    std::uniform_int_distribution<int> dist_y(1, maze_height_ - 2);

    for (int attempt = 0; attempt < 1000; ++attempt) {
        const int x = dist_x(rng_);
        const int y = dist_y(rng_);
        if (is_walkable(x, y) &&
            !is_occupied_by_treasure(x, y, proto::MAX_TREASURES) &&
            !is_occupied_by_player(x, y)) {
            return {x, y};
        }
    }
    return {1, 1};
}

} // namespace maze::server
