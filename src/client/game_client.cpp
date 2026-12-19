#include "game_client.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <thread>

#include "ftxui/component/component.hpp"
#include "ftxui/component/event.hpp"
#include "ftxui/component/screen_interactive.hpp"
#include "ftxui/dom/elements.hpp"
#include "ftxui/screen/color.hpp"
#include "ftxui/screen/terminal.hpp"

namespace maze::client {

namespace colors {
    using namespace ftxui;
    const auto WALL         = Color::GrayDark;
    const auto PLAYER       = Color::GreenLight;
    const auto OTHER        = Color::Cyan;
    const auto TRAIL        = Color::GrayDark;
    const auto GOLD         = Color::YellowLight;
    const auto GEM          = Color::MagentaLight;
    const auto HEADER       = Color::MagentaLight;
    const auto SCORE        = Color::Green;
    const auto LATENCY_GOOD = Color::GreenLight;
    const auto LATENCY_OK   = Color::Yellow;
    const auto LATENCY_BAD  = Color::RedLight;
    const auto BORDER       = Color::BlueLight;
    const auto TIMER        = Color::RedLight;
}

namespace {

std::string format_duration_us(uint64_t us) {
    char buf[32]{};
    if (us < 1000ULL) {
        std::snprintf(buf, sizeof(buf), "%llu us", static_cast<unsigned long long>(us));
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f ms", static_cast<double>(us) / 1000.0);
    }
    return std::string(buf);
}

std::pair<int, int> dir_delta(proto::Dir dir) noexcept {
    switch (dir) {
        case proto::Dir::Up:    return {0, -1};
        case proto::Dir::Down:  return {0, 1};
        case proto::Dir::Left:  return {-1, 0};
        case proto::Dir::Right: return {1, 0};
        default:                return {0, 0};
    }
}

ftxui::Color rtt_color(uint64_t us) {
    if (us < 2000ULL) return colors::LATENCY_GOOD;
    if (us < 10000ULL) return colors::LATENCY_OK;
    return colors::LATENCY_BAD;
}

} // namespace

GameClient::GameClient(const ClientConfig& config) : config_(config) {
    network_ = std::make_unique<net::NetClient>();
}

GameClient::~GameClient() {
    running_.store(false, std::memory_order_release);
    if (network_) {
        network_->stop();
    }
}

void GameClient::run() {
    std::cout << "Connecting to " << config_.server_ip << ':' << config_.port << "...\n";
    if (!network_->connect(config_.server_ip, config_.port)) {
        std::cerr << "Failed to connect to server!\n";
        return;
    }

    running_.store(true, std::memory_order_release);
    state_.connected = true;

    render_loop();

    running_.store(false, std::memory_order_release);
    network_->stop();
}

void GameClient::send_join() {
    proto::JoinMsg join;
    join.set_name(config_.player_name);
    const std::size_t len = proto::serialize(
        send_buffer_.data(), proto::MsgType::Join, join, proto::PROTOCOL_VERSION);
    (void)network_->send(send_buffer_.data(), len, true);
}

void GameClient::send_move(proto::Dir dir) {
    if (!state_.welcomed || state_.game_over || state_.disconnected) {
        return;
    }

    const uint32_t seq = ++move_seq_;
    const auto [dx, dy] = dir_delta(dir);
    const int nx = static_cast<int>(state_.predicted_x) + dx;
    const int ny = static_cast<int>(state_.predicted_y) + dy;

    // Instant local prediction against cached maze grid (frame-0 responsiveness)
    if (is_walkable(nx, ny)) {
        record_trail(state_.predicted_x, state_.predicted_y);
        state_.predicted_x = static_cast<uint16_t>(nx);
        state_.predicted_y = static_cast<uint16_t>(ny);
    }

    // Store unacknowledged move for authoritative reconciliation
    if (pending_count_ == pending_.size()) {
        pending_head_ = (pending_head_ + 1) % pending_.size();
        --pending_count_;
    }
    const std::size_t tail = (pending_head_ + pending_count_) % pending_.size();
    pending_[tail] = {seq, dir};
    ++pending_count_;

    proto::MoveMsg move;
    move.player_id = state_.my_id;
    move.direction = dir;
    move.sequence = seq;
    move.client_ts_us = core::HighResClock::now_us();

    const std::size_t len = proto::serialize(
        send_buffer_.data(), proto::MsgType::Move, move);
    (void)network_->send(send_buffer_.data(), len, false);
}

void GameClient::process_network() {
    net::ControlEvent evt{};
    while (network_->poll_control(evt)) {
        switch (evt.kind) {
            case net::ControlEvent::Kind::Welcome:
                handle_welcome(evt.data, evt.len);
                break;
            case net::ControlEvent::Kind::GameOver:
                handle_game_over(evt.data, evt.len);
                break;
            case net::ControlEvent::Kind::Kick:
                handle_kick(evt.data, evt.len);
                break;
            case net::ControlEvent::Kind::Disconnected:
                if (!state_.game_over) {
                    state_.disconnected = true;
                    state_.connected = false;
                    if (state_.status_message.empty()) {
                        state_.status_message = "Lost connection to server.";
                    }
                }
                break;
        }
    }

    net::ClientSnapshot snap{};
    if (network_->load_latest_snapshot(last_snap_seq_, snap)) {
        handle_snapshot(snap);
    }
}

void GameClient::handle_welcome(const uint8_t* data, std::size_t len) {
    const auto* welcome = proto::parse_payload<proto::WelcomeMsg>(data, len);
    if (!welcome) return;

    state_.my_id = welcome->player_id;
    state_.auth_x = welcome->start_x;
    state_.auth_y = welcome->start_y;
    state_.predicted_x = welcome->start_x;
    state_.predicted_y = welcome->start_y;
    state_.maze_width = welcome->maze_width;
    state_.maze_height = welcome->maze_height;
    state_.time_remaining = welcome->game_duration_secs;
    state_.server_tick_rate = welcome->server_tick_rate;

    const std::size_t maze_offset = sizeof(proto::MsgHeader) + sizeof(proto::WelcomeMsg);
    const std::size_t maze_size = static_cast<std::size_t>(welcome->maze_width) * welcome->maze_height;
    if (len >= maze_offset + maze_size) {
        state_.maze_data.assign(data + maze_offset, data + maze_offset + maze_size);
        state_.welcomed = true;
    }
}

void GameClient::handle_snapshot(const net::ClientSnapshot& snap) {
    state_.server_tick = snap.header.tick;
    state_.server_tick_proc_us = snap.header.server_tick_proc_us;
    state_.time_remaining = snap.header.time_remaining_secs;
    for (std::size_t i = 0; i < proto::MAX_TREASURES; ++i) {
        state_.treasures[i] = snap.header.treasures[i];
    }

    const int count = std::min<int>(snap.header.player_count, static_cast<int>(proto::MAX_PLAYERS));
    state_.player_count = count;

    const uint64_t now_us = core::HighResClock::now_us();

    for (int i = 0; i < count; ++i) {
        const auto& ps = snap.players[i];
        auto& dst = state_.players[i];
        dst.id = ps.id;
        dst.x = ps.x;
        dst.y = ps.y;
        dst.score = ps.score;
        std::memcpy(dst.name, ps.name, sizeof(ps.name));
        dst.active = true;

        if (ps.id == state_.my_id) {
            state_.auth_x = ps.x;
            state_.auth_y = ps.y;
            state_.my_score = ps.score;

            if (ps.last_ack_seq > state_.last_ack_seq && ps.last_client_ts_us > 0 &&
                now_us >= ps.last_client_ts_us) {
                const uint64_t rtt_us = now_us - ps.last_client_ts_us;
                // Guard against absurd stale spikes on first packet
                if (rtt_us < 5'000'000ULL) {
                    rtt_stats_us_.record(rtt_us);
                }
            }

            if (state_.welcomed) {
                reconcile_prediction(ps.x, ps.y, ps.last_ack_seq);
            }
            state_.last_ack_seq = ps.last_ack_seq;
        }
    }

    for (int i = count; i < static_cast<int>(proto::MAX_PLAYERS); ++i) {
        state_.players[i].active = false;
    }
}

void GameClient::reconcile_prediction(uint16_t auth_x, uint16_t auth_y, uint32_t ack_seq) {
    // Discard moves already processed by the server
    while (pending_count_ > 0 && pending_[pending_head_].sequence <= ack_seq) {
        pending_head_ = (pending_head_ + 1) % pending_.size();
        --pending_count_;
    }

    // Replay remaining unacknowledged moves on top of authoritative state
    int rx = auth_x;
    int ry = auth_y;
    for (std::size_t i = 0; i < pending_count_; ++i) {
        const auto& pm = pending_[(pending_head_ + i) % pending_.size()];
        const auto [dx, dy] = dir_delta(pm.direction);
        if (is_walkable(rx + dx, ry + dy)) {
            rx += dx;
            ry += dy;
        }
    }

    if (rx != state_.predicted_x || ry != state_.predicted_y) {
        state_.predicted_x = static_cast<uint16_t>(rx);
        state_.predicted_y = static_cast<uint16_t>(ry);
        ++state_.reconciliations;
    }
}

void GameClient::handle_game_over(const uint8_t* data, std::size_t len) {
    const auto* msg = proto::parse_payload<proto::GameOverMsg>(data, len);
    if (!msg) return;
    state_.game_over = true;
    state_.winner_id = msg->winner_id;
    state_.winner_score = msg->winner_score;
    std::memcpy(state_.winner_name, msg->winner_name, sizeof(state_.winner_name));
}

void GameClient::handle_kick(const uint8_t* data, std::size_t len) {
    const auto* msg = proto::parse_payload<proto::KickMsg>(data, len);
    state_.disconnected = true;
    state_.connected = false;
    state_.status_message = msg ? std::string("Kicked: ") + msg->reason : "Kicked by server.";
}

void GameClient::record_trail(int x, int y) {
    trail_[trail_idx_] = {x, y};
    trail_idx_ = (trail_idx_ + 1) % trail_.size();
}

bool GameClient::is_walkable(int x, int y) const noexcept {
    if (x < 0 || x >= state_.maze_width || y < 0 || y >= state_.maze_height) return false;
    const std::size_t idx = static_cast<std::size_t>(y * state_.maze_width + x);
    return idx < state_.maze_data.size() && state_.maze_data[idx] == 0;
}

bool GameClient::is_in_trail(int x, int y) const noexcept {
    for (const auto& pt : trail_) {
        if (pt.x == x && pt.y == y) return true;
    }
    return false;
}

void GameClient::render_loop() {
    using namespace ftxui;

    auto screen = ScreenInteractive::Fullscreen();
    network_->set_wakeup_callback([&screen] {
        screen.Post(Event::Custom);
    });

    network_->start();
    send_join();

    auto build_scoreboard = [&] {
        struct Entry {
            std::string name;
            uint16_t score;
            bool is_me;
        };
        std::vector<Entry> sorted;
        sorted.reserve(static_cast<std::size_t>(state_.player_count));
        for (int i = 0; i < state_.player_count; ++i) {
            if (!state_.players[i].active) continue;
            sorted.push_back({
                state_.players[i].name,
                state_.players[i].score,
                state_.players[i].id == state_.my_id
            });
        }
        std::sort(sorted.begin(), sorted.end(),
                  [](const Entry& a, const Entry& b) { return a.score > b.score; });

        Elements rows;
        rows.push_back(text(" SCOREBOARD ") | bold | color(colors::HEADER) | center);
        rows.push_back(separator());

        int rank = 1;
        for (const auto& e : sorted) {
            std::string line = std::to_string(rank++) + ". " + e.name +
                               "  " + std::to_string(e.score);
            auto row = text(line);
            rows.push_back(e.is_me ? (row | bold | color(colors::PLAYER))
                                   : (row | color(colors::SCORE)));
        }
        if (sorted.empty()) {
            rows.push_back(text("Waiting...") | dim | center);
        }
        return rows;
    };

    auto renderer = Renderer([&] {
        process_network();

        if (state_.game_over) {
            const bool i_won = (state_.winner_id != 0 && state_.winner_id == state_.my_id);
            const auto rtt = rtt_stats_us_.summarize();
            Elements board = build_scoreboard();

            return vbox({
                text(""),
                text("GAME OVER") | bold | center | color(colors::HEADER),
                text(i_won ? "VICTORY!" : std::string("Winner: ") + state_.winner_name)
                    | bold | center | color(i_won ? Color::GreenLight : Color::YellowLight),
                text("Winning Score: " + std::to_string(state_.winner_score)) | center,
                text(""),
                vbox(std::move(board)) | border | color(colors::BORDER) | center,
                text(""),
                (rtt.count > 0
                    ? text("RTT p50: " + format_duration_us(rtt.p50) +
                           " | p99: " + format_duration_us(rtt.p99)) | dim | center
                    : text("")),
                text("Press Q to quit") | dim | center,
                text(""),
            }) | center | border | color(colors::BORDER);
        }

        if (state_.disconnected) {
            return vbox({
                text("DISCONNECTED") | bold | color(Color::RedLight) | center,
                text(""),
                text(state_.status_message) | center,
                text(""),
                text("Press Q to quit") | dim | center,
            }) | center | border | color(colors::BORDER);
        }

        if (!state_.welcomed) {
            return vbox({
                text("Connecting to " + config_.server_ip + ":" + std::to_string(config_.port) + "...")
                    | bold | center,
                text(""),
                spinner(14, state_.server_tick) | center,
                text(""),
                text("Press Q to cancel") | dim | center,
            }) | center | border | color(colors::BORDER);
        }

        // Adapt maze viewport automatically to terminal dimensions
        const auto term = Terminal::Size();
        const int max_cols = std::max(7, (term.dimx - 32) / 2);
        const int max_rows = std::max(7, term.dimy - 6);

        int x0 = 0, y0 = 0;
        int x1 = state_.maze_width, y1 = state_.maze_height;
        if (state_.maze_width > max_cols) {
            const int half = max_cols / 2;
            x0 = std::clamp(static_cast<int>(state_.predicted_x) - half, 0, state_.maze_width - max_cols);
            x1 = x0 + max_cols;
        }
        if (state_.maze_height > max_rows) {
            const int half = max_rows / 2;
            y0 = std::clamp(static_cast<int>(state_.predicted_y) - half, 0, state_.maze_height - max_rows);
            y1 = y0 + max_rows;
        }

        Elements maze_rows;
        maze_rows.reserve(static_cast<std::size_t>(y1 - y0));

        for (int y = y0; y < y1; ++y) {
            Elements row;
            row.reserve(static_cast<std::size_t>(x1 - x0));
            for (int x = x0; x < x1; ++x) {
                const bool wall = !is_walkable(x, y);
                const bool is_me = (x == state_.predicted_x && y == state_.predicted_y);

                bool is_other = false;
                if (!is_me && !wall) {
                    for (int p = 0; p < state_.player_count; ++p) {
                        if (state_.players[p].active &&
                            state_.players[p].id != state_.my_id &&
                            state_.players[p].x == x &&
                            state_.players[p].y == y) {
                            is_other = true;
                            break;
                        }
                    }
                }

                bool is_gold = false;
                bool is_gem = false;
                if (!is_me && !is_other && !wall) {
                    for (const auto& t : state_.treasures) {
                        if (t.value > 0 && t.x == x && t.y == y) {
                            if (t.kind == static_cast<uint8_t>(proto::TreasureKind::Gold)) {
                                is_gold = true;
                            } else {
                                is_gem = true;
                            }
                            break;
                        }
                    }
                }

                if (is_me) {
                    row.push_back(text("◉ ") | bold | color(colors::PLAYER));
                } else if (is_other) {
                    row.push_back(text("● ") | bold | color(colors::OTHER));
                } else if (is_gold) {
                    row.push_back(text("★ ") | bold | color(colors::GOLD));
                } else if (is_gem) {
                    row.push_back(text("◆ ") | bold | color(colors::GEM));
                } else if (wall) {
                    row.push_back(text("██") | color(colors::WALL));
                } else if (is_in_trail(x, y)) {
                    row.push_back(text("· ") | color(colors::TRAIL));
                } else {
                    row.push_back(text("  "));
                }
            }
            maze_rows.push_back(hbox(std::move(row)));
        }

        const auto maze_box = vbox(std::move(maze_rows)) | center | flex;

        // Live telemetry panel
        const auto rtt = rtt_stats_us_.summarize();
        const int mins = state_.time_remaining / 60;
        const int secs = state_.time_remaining % 60;
        std::string time_str = std::to_string(mins) + ":" + (secs < 10 ? "0" : "") + std::to_string(secs);

        const std::string rtt_last_str = rtt.count ? format_duration_us(rtt.last) : "--";
        const std::string rtt_p50_str  = rtt.count ? format_duration_us(rtt.p50)  : "--";
        const std::string rtt_p99_str  = rtt.count ? format_duration_us(rtt.p99)  : "--";

        auto info_panel = vbox({
            text(" MATCH ") | bold | color(colors::HEADER) | center,
            separator(),
            hbox({text("Time:    ") | dim, text(time_str) | bold | color(colors::TIMER)}),
            hbox({text("Score:   ") | dim, text(std::to_string(state_.my_score)) | bold | color(colors::SCORE)}),
            hbox({text("Pos:     ") | dim,
                  text("(" + std::to_string(state_.predicted_x) + "," + std::to_string(state_.predicted_y) + ")")}),
            hbox({text("Players: ") | dim, text(std::to_string(state_.player_count))}),
            separator(),
            text(" TELEMETRY ") | bold | color(colors::HEADER) | center,
            separator(),
            hbox({text("RTT:     ") | dim,
                  text(rtt_last_str) | bold | color(rtt.count ? rtt_color(rtt.last) : Color::GrayLight)}),
            hbox({text("p50/p99: ") | dim, text(rtt_p50_str + " / " + rtt_p99_str)}),
            hbox({text("Server:  ") | dim,
                  text(std::to_string(state_.server_tick_rate) + "Hz | " +
                       std::to_string(state_.server_tick_proc_us) + "us")}),
            hbox({text("Pred/Ack:") | dim,
                  text(" " + std::to_string(move_seq_) + "/" + std::to_string(state_.last_ack_seq) +
                       " (fix " + std::to_string(state_.reconciliations) + ")")}),
            separator(),
            text(" CONTROLS ") | bold | color(colors::HEADER) | center,
            separator(),
            text("WASD / Arrows: Move") | dim,
            text("Q: Quit") | dim,
        }) | border | color(colors::BORDER);

        auto scoreboard = vbox(build_scoreboard()) | border | color(colors::BORDER) | flex;

        auto title = hbox({
            text(" HFT Maze v2 ") | bold | color(colors::HEADER),
            text("│ ") | color(colors::BORDER),
            text(config_.player_name) | bold | color(colors::PLAYER),
            filler(),
            text("★+3 ") | bold | color(colors::GOLD),
            text("◆+1 ") | bold | color(colors::GEM),
            text("◉You ") | color(colors::PLAYER),
            text("●P ") | color(colors::OTHER),
        });

        return vbox({
            title,
            separator(),
            hbox({
                maze_box | border | color(colors::BORDER) | flex,
                vbox({
                    info_panel,
                    scoreboard,
                }) | size(WIDTH, GREATER_THAN, 26),
            }) | flex,
        }) | border | color(colors::BORDER);
    });

    auto component = CatchEvent(renderer, [&](Event event) {
        if (event == Event::Character('q') || event == Event::Character('Q')) {
            running_.store(false, std::memory_order_release);
            screen.Exit();
            return true;
        }
        if (event == Event::Character('w') || event == Event::Character('W') ||
            event == Event::ArrowUp) {
            send_move(proto::Dir::Up);
            return true;
        }
        if (event == Event::Character('s') || event == Event::Character('S') ||
            event == Event::ArrowDown) {
            send_move(proto::Dir::Down);
            return true;
        }
        if (event == Event::Character('a') || event == Event::Character('A') ||
            event == Event::ArrowLeft) {
            send_move(proto::Dir::Left);
            return true;
        }
        if (event == Event::Character('d') || event == Event::Character('D') ||
            event == Event::ArrowRight) {
            send_move(proto::Dir::Right);
            return true;
        }
        return false;
    });

    // Light fallback timer so spinner/countdown stays smooth even if idle
    std::atomic<bool> timer_alive{true};
    std::thread heartbeat([&] {
        while (timer_alive.load(std::memory_order_relaxed) &&
               running_.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            screen.Post(Event::Custom);
        }
    });

    screen.Loop(component);

    timer_alive.store(false, std::memory_order_relaxed);
    network_->stop();
    if (heartbeat.joinable()) {
        heartbeat.join();
    }
}

} // namespace maze::client
