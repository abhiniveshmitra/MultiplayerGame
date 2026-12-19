#include "game_server.h"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <limits>
#include <thread>

#include "core/cpu_hint.h"
#include "net/enet_alloc.h"

namespace maze::server {

GameServer::GameServer(const GameConfig& config)
    : config_(config),
      sim_(SimConfig{config.maze_size, config.tick_rate, config.game_duration,
                     config.maze_seed, config.bot_count}) {
    config_.maze_size = sim_.config().maze_size;
    config_.tick_rate = sim_.config().tick_rate;
    config_.game_duration = sim_.config().game_duration;
    config_.bot_count = sim_.config().bot_count;

    if (!config_.record_path.empty()) {
        core::JournalHeader hdr;
        hdr.maze_seed = sim_.resolved_seed();
        hdr.maze_size = static_cast<uint16_t>(sim_.maze_width());
        hdr.tick_rate = static_cast<uint16_t>(config_.tick_rate);
        hdr.bot_count = static_cast<uint16_t>(config_.bot_count);
        hdr.game_duration = static_cast<uint16_t>(config_.game_duration);
        if (journal_.open(config_.record_path, hdr)) {
            sim_.attach_journal(&journal_);
            std::cout << "[REC] Recording deterministic journal -> " << config_.record_path << '\n';
        } else {
            std::cerr << "[REC] Failed to open journal file: " << config_.record_path << '\n';
        }
    }

    network_ = std::make_unique<net::NetServer>(config_.port, config_.busy_poll, config_.socket_buf_kb);
    network_->set_maze_bytes(sim_.maze_data().data(), sim_.maze_data().size());

    std::cout << "[GAME] Maze " << sim_.maze_width() << "x" << sim_.maze_height()
              << " (seed " << sim_.resolved_seed() << ", braided loops)"
              << " | Tick: " << config_.tick_rate << " Hz"
              << " | Duration: " << config_.game_duration << "s"
              << " | Bots: " << config_.bot_count << " (BFS)\n";
}

GameServer::~GameServer() {
    stop();
}

void GameServer::run() {
    running_.store(true, std::memory_order_release);
    network_->start();
    std::cout << "[GAME] Server running. Press Ctrl+C to stop early.\n" << std::flush;
    game_loop();
}

void GameServer::start_async() {
    if (running_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    network_->start();
    game_thread_ = std::thread(&GameServer::game_loop, this);
}

void GameServer::stop() noexcept {
    running_.store(false, std::memory_order_release);
    if (game_thread_.joinable()) {
        game_thread_.join();
    }
    if (network_) {
        network_->stop();
    }
    journal_.close();
}

void GameServer::game_loop() {
    const uint64_t tick_ns = 1'000'000'000ULL / static_cast<uint64_t>(config_.tick_rate);
    const uint64_t spin_margin_ns = config_.busy_poll ? tick_ns : 400'000ULL;
    uint64_t next_tick_ns = core::HighResClock::now_ns();
    uint16_t last_proc_us = 0;

    while (running_.load(std::memory_order_relaxed)) {
        const uint64_t tick_start_ns = core::HighResClock::now_ns();

        process_commands();
        sim_.step_tick();

        if ((sim_.tick() % static_cast<uint32_t>(config_.tick_rate)) == 0) {
            sim_.check_inactivity([this](uint16_t peer_slot, uint32_t session_id) {
                proto::KickMsg kick;
                kick.set_reason("Inactivity timeout");
                network_->send_kick(peer_slot, session_id, kick);
            });
        }

        if (sim_.is_time_up()) {
            break;
        }

        publish_state(last_proc_us);

        const uint64_t proc_ns = core::HighResClock::now_ns() - tick_start_ns;
        tick_hist_ns_.record(proc_ns);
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
            case net::NetCommand::Kind::Join: {
                proto::JoinMsg j{};
                std::memcpy(&j, cmd.payload, sizeof(j));
                const auto res = sim_.apply_join(
                    cmd.slot, cmd.session_id, j.username, sizeof(j.username), cmd.protocol_version);
                if (res.accepted) {
                    network_->send_welcome(cmd.slot, cmd.session_id, res.welcome);
                } else {
                    proto::KickMsg kick;
                    kick.set_reason(res.reject_reason);
                    network_->send_kick(cmd.slot, cmd.session_id, kick);
                }
                break;
            }
            case net::NetCommand::Kind::Move: {
                proto::MoveMsg m{};
                std::memcpy(&m, cmd.payload, sizeof(m));
                (void)sim_.apply_move(cmd.slot, cmd.session_id, m.direction, m.sequence, m.client_ts_us);
                break;
            }
            case net::NetCommand::Kind::Disconnect:
                (void)sim_.apply_disconnect(cmd.slot, cmd.session_id);
                break;
        }
        ++processed;
    }
}

void GameServer::publish_state(uint16_t tick_proc_us) {
    net::WorldSnapshot snap{};
    sim_.build_snapshot(snap.header, snap.players, core::HighResClock::now_us(), tick_proc_us);
    network_->publish_snapshot(snap);
}

void GameServer::end_game() {
    const auto winner = sim_.find_winner();
    proto::GameOverMsg gameover{};
    gameover.winner_id = winner.id;
    gameover.winner_score = winner.score;
    std::memcpy(gameover.winner_name, winner.name, sizeof(gameover.winner_name));

    network_->broadcast_game_over(gameover);
    running_.store(false, std::memory_order_release);
    network_->stop();
    journal_.close();
    print_summary(winner);
}

void GameServer::print_summary(const WinnerInfo& winner) const {
    const auto stats = tick_hist_ns_.summarize();
    const auto alloc = net::enet_slab_stats();
    const double hit_pct = alloc.total_allocs > 0
        ? (100.0 * static_cast<double>(alloc.slab_hits) / static_cast<double>(alloc.total_allocs))
        : 100.0;

    std::cout << "\n  +------------------------------------------------+\n"
              << "  |                 Match Complete                 |\n"
              << "  +------------------------------------------------+\n"
              << "  | Winner:       " << (winner.slot_index >= 0 ? winner.name : "Nobody")
              << " (score " << winner.score << ")\n"
              << "  | State Hash:   0x" << std::hex << std::setw(8) << std::setfill('0')
              << sim_.state_hash() << std::dec << std::setfill(' ') << '\n'
              << "  | Ticks Run:    " << sim_.tick() << " (overruns: " << missed_ticks_ << ")\n"
              << "  | Packets I/O:  " << network_->packets_in()
              << " in / " << network_->packets_out() << " out"
              << " (malformed: " << network_->malformed_packets() << ")\n"
              << "  | Hardening:    " << sim_.rate_limited_moves() << " rate-limited, "
              << sim_.invalid_moves() << " invalid moves\n"
              << "  | ENet Slab:    " << std::fixed << std::setprecision(1) << hit_pct
              << "% hit (" << alloc.slab_hits << "/" << alloc.total_allocs
              << ", fallback: " << alloc.fallback_allocs << ")\n"
              << "  | Tick Proc us: p50=" << std::setprecision(2) << (stats.p50 / 1000.0)
              << " p95=" << (stats.p95 / 1000.0)
              << " p99=" << (stats.p99 / 1000.0)
              << " p99.9=" << (stats.p999 / 1000.0)
              << " max=" << (stats.max / 1000.0) << '\n';
    if (journal_.records_written() > 0) {
        std::cout << "  | Journal:      " << journal_.records_written()
                  << " records -> " << config_.record_path << '\n';
    }
    std::cout << "  +------------------------------------------------+\n";
}

} // namespace maze::server
