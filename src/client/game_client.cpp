#include "game_client.h"

#include <iostream>
#include <thread>
#include <chrono>
#include <cstring>
#include <algorithm>
#include <memory>
#include <optional>

#include "ftxui/component/component.hpp"
#include "ftxui/component/screen_interactive.hpp"
#include "ftxui/component/event.hpp"
#include "ftxui/dom/elements.hpp"
#include "ftxui/screen/color.hpp"

namespace maze::client {

// ── Color palette ──────────────────────────────────────────────────────────
namespace colors {
    using namespace ftxui;
    const auto WALL     = Color::GrayDark;
    const auto PATH     = Color::Black;
    const auto PLAYER   = Color::Green;
    const auto OTHER    = Color::Cyan;
    const auto TREASURE = Color::Yellow;
    const auto HEADER   = Color::MagentaLight;
    const auto SCORE    = Color::GreenLight;
    const auto LATENCY_GOOD = Color::Green;
    const auto LATENCY_OK   = Color::Yellow;
    const auto LATENCY_BAD  = Color::Red;
    const auto BORDER   = Color::Blue;
    const auto TIMER    = Color::RedLight;
}

GameClient::GameClient(const ClientConfig& config)
    : config_(config) {
    network_ = std::make_unique<net::NetClient>();
}

GameClient::~GameClient() {
    running_ = false;
    if (network_) {
        network_->stop();
    }
}

void GameClient::run() {
    std::cout << "Connecting to " << config_.server_ip << ":" << config_.port << "..." << std::endl;

    if (!network_->connect(config_.server_ip, config_.port)) {
        std::cerr << "Failed to connect to server!" << std::endl;
        return;
    }

    running_ = true;
    state_.connected = true;

    // Start network receive thread
    network_->start();

    // Send join message
    send_join();

    // Run the FTXUI render loop (blocks until quit)
    render_loop();

    running_ = false;
    network_->stop();
}

void GameClient::send_join() {
    proto::JoinMsg join;
    join.set_name(config_.player_name);
    auto len = proto::serialize(send_buffer_.data(), proto::MsgType::Join, join);
    network_->send(send_buffer_.data(), len, true);
}

void GameClient::send_move(proto::Dir dir) {
    proto::MoveMsg move;
    move.player_id = state_.my_id;
    move.direction = dir;
    move.sequence = ++move_seq_;
    move.client_ts_us = core::HighResClock::now_us();

    auto len = proto::serialize(send_buffer_.data(), proto::MsgType::Move, move);
    network_->send(send_buffer_.data(), len, false);  // Unreliable for speed
}

void GameClient::process_events() {
    std::optional<net::NetEvent> evt;
    while ((evt = network_->poll_event()).has_value()) {
        if (evt->data.size() < sizeof(proto::MsgHeader)) continue;

        const auto* header = proto::parse_header(evt->data.data(), evt->data.size());
        if (!header) continue;

        switch (header->type) {
            case proto::MsgType::Welcome:
                handle_welcome(evt->data.data(), evt->data.size());
                break;
            case proto::MsgType::StateSnap:
                handle_state_snapshot(evt->data.data(), evt->data.size());
                break;
            case proto::MsgType::GameOver:
                handle_game_over(evt->data.data(), evt->data.size());
                break;
            case proto::MsgType::Kick:
                handle_kick(evt->data.data(), evt->data.size());
                break;
            default:
                break;
        }
    }
}

void GameClient::handle_welcome(const uint8_t* data, std::size_t len) {
    if (len < sizeof(proto::MsgHeader) + sizeof(proto::WelcomeMsg)) return;

    const auto* welcome = proto::parse_payload<proto::WelcomeMsg>(data, len);
    if (!welcome) return;

    std::lock_guard<std::mutex> lock(state_mutex_);
    state_.my_id = welcome->player_id;
    state_.my_x = welcome->start_x;
    state_.my_y = welcome->start_y;
    state_.maze_width = welcome->maze_width;
    state_.maze_height = welcome->maze_height;
    state_.treasure_x = welcome->treasure_x;
    state_.treasure_y = welcome->treasure_y;
    state_.time_remaining = welcome->game_duration_secs;

    // Extract maze data from after the WelcomeMsg struct
    std::size_t maze_offset = sizeof(proto::MsgHeader) + sizeof(proto::WelcomeMsg);
    std::size_t maze_size = static_cast<std::size_t>(welcome->maze_width) * welcome->maze_height;
    if (len >= maze_offset + maze_size) {
        state_.maze_data.assign(data + maze_offset, data + maze_offset + maze_size);
    }
}

void GameClient::handle_state_snapshot(const uint8_t* data, std::size_t len) {
    if (len < sizeof(proto::MsgHeader) + sizeof(proto::StateSnapHeader)) return;

    const auto* snap = proto::parse_payload<proto::StateSnapHeader>(data, len);
    if (!snap) return;

    std::lock_guard<std::mutex> lock(state_mutex_);
    state_.server_tick = snap->tick;
    state_.treasure_x = snap->treasure_x;
    state_.treasure_y = snap->treasure_y;
    state_.time_remaining = snap->time_remaining_secs;

    // Parse player states
    std::size_t players_offset = sizeof(proto::MsgHeader) + sizeof(proto::StateSnapHeader);
    state_.player_count = snap->player_count;

    for (int i = 0; i < snap->player_count && i < 32; ++i) {
        std::size_t ps_offset = players_offset + i * sizeof(proto::PlayerState);
        if (ps_offset + sizeof(proto::PlayerState) > len) break;

        const auto* ps = reinterpret_cast<const proto::PlayerState*>(data + ps_offset);
        state_.players[i].id = ps->id;
        state_.players[i].x = ps->x;
        state_.players[i].y = ps->y;
        state_.players[i].score = ps->score;
        std::memcpy(state_.players[i].name, ps->name, sizeof(ps->name));
        state_.players[i].active = true;

        if (ps->id == state_.my_id) {
            state_.my_x = ps->x;
            state_.my_y = ps->y;
            state_.my_score = ps->score;
        }
    }

    // Clear inactive slots
    for (int i = snap->player_count; i < 32; ++i) {
        state_.players[i].active = false;
    }
}

void GameClient::handle_game_over(const uint8_t* data, std::size_t len) {
    const auto* msg = proto::parse_payload<proto::GameOverMsg>(data, len);
    if (!msg) return;

    std::lock_guard<std::mutex> lock(state_mutex_);
    state_.game_over = true;
    state_.winner_score = msg->winner_score;
    std::memcpy(state_.winner_name, msg->winner_name, sizeof(state_.winner_name));
}

void GameClient::handle_kick(const uint8_t* data, std::size_t len) {
    (void)data; (void)len;
    std::lock_guard<std::mutex> lock(state_mutex_);
    state_.connected = false;
    running_ = false;
}

void GameClient::render_loop() {
    using namespace ftxui;

    auto screen = ScreenInteractive::Fullscreen();

    // The renderer — produces the entire game UI each frame
    auto renderer = Renderer([this] {
        // Process network events each frame
        process_events();

        std::lock_guard<std::mutex> lock(state_mutex_);

        if (state_.game_over) {
            // Game over screen
            bool i_won = (std::string(state_.winner_name) == config_.player_name);
            return vbox({
                text("") | center,
                text("╔═══════════════════════════════════╗") | center | color(colors::HEADER),
                text("║          GAME OVER!               ║") | center | color(colors::HEADER),
                text("╚═══════════════════════════════════╝") | center | color(colors::HEADER),
                text("") | center,
                text(std::string("  Winner: ") + state_.winner_name) | center | bold |
                    color(i_won ? Color::Green : Color::Yellow),
                text("  Score: " + std::to_string(state_.winner_score)) | center | bold,
                text("") | center,
                text(i_won ? "  🏆 Congratulations! 🏆" : "  Better luck next time!") | center,
                text("") | center,
                text("  Press Q to quit") | center | dim,
            }) | border | color(colors::BORDER);
        }

        if (!state_.connected || state_.maze_data.empty()) {
            return vbox({
                text("Connecting to server...") | center | bold,
                text("") | center,
                spinner(4, state_.server_tick) | center,
            }) | border;
        }

        // ── Build maze view ────────────────────────────────────
        Elements maze_rows;
        int view_radius = 12;
        int view_x_start = std::max(0, static_cast<int>(state_.my_x) - view_radius);
        int view_y_start = std::max(0, static_cast<int>(state_.my_y) - view_radius);
        int view_x_end = std::min(state_.maze_width, static_cast<int>(state_.my_x) + view_radius + 1);
        int view_y_end = std::min(state_.maze_height, static_cast<int>(state_.my_y) + view_radius + 1);

        for (int y = view_y_start; y < view_y_end; ++y) {
            Elements row_elements;
            for (int x = view_x_start; x < view_x_end; ++x) {
                int idx = y * state_.maze_width + x;
                bool is_wall = (idx < static_cast<int>(state_.maze_data.size()))
                              ? (state_.maze_data[idx] != 0) : true;

                // Check if a player is here
                bool is_me = (x == state_.my_x && y == state_.my_y);
                bool is_treasure = (x == state_.treasure_x && y == state_.treasure_y);
                bool is_other_player = false;
                std::string other_name;

                for (int p = 0; p < state_.player_count; ++p) {
                    if (state_.players[p].active &&
                        state_.players[p].x == x &&
                        state_.players[p].y == y &&
                        state_.players[p].id != state_.my_id) {
                        is_other_player = true;
                        other_name = state_.players[p].name;
                        break;
                    }
                }

                std::string cell;
                Color cell_color = colors::PATH;
                Color bg_color = colors::PATH;

                if (is_me) {
                    cell = "◉ ";
                    cell_color = colors::PLAYER;
                    bg_color = Color::Default;
                } else if (is_other_player) {
                    cell = "● ";
                    cell_color = colors::OTHER;
                    bg_color = Color::Default;
                } else if (is_treasure && !is_wall) {
                    cell = "★ ";
                    cell_color = colors::TREASURE;
                    bg_color = Color::Default;
                } else if (is_wall) {
                    cell = "██";
                    cell_color = colors::WALL;
                    bg_color = colors::WALL;
                } else {
                    cell = "  ";
                    bg_color = Color::Default;
                }

                row_elements.push_back(
                    text(cell) | color(cell_color) | bgcolor(bg_color)
                );
            }
            maze_rows.push_back(hbox(std::move(row_elements)));
        }

        auto maze_element = vbox(std::move(maze_rows)) | border |
                           color(colors::BORDER);

        // ── Build scoreboard ──────────────────────────────────
        Elements score_rows;
        score_rows.push_back(
            text("  ══ SCOREBOARD ══  ") | bold | color(colors::HEADER)
        );
        score_rows.push_back(separator());

        // Sort players by score descending
        struct PSorted { std::string name; uint16_t score; bool is_me; };
        std::vector<PSorted> sorted;
        for (int i = 0; i < state_.player_count; ++i) {
            if (!state_.players[i].active) continue;
            PSorted ps;
            ps.name = state_.players[i].name;
            ps.score = state_.players[i].score;
            ps.is_me = (state_.players[i].id == state_.my_id);
            sorted.push_back(ps);
        }
        std::sort(sorted.begin(), sorted.end(),
                  [](const PSorted& a, const PSorted& b) { return a.score > b.score; });

        int rank = 1;
        for (const auto& ps : sorted) {
            std::string line = " " + std::to_string(rank) + ". " + ps.name +
                             "  " + std::to_string(ps.score);
            auto elem = text(line);
            if (ps.is_me) {
                elem = elem | bold | color(colors::PLAYER);
            } else {
                elem = elem | color(colors::SCORE);
            }
            score_rows.push_back(elem);
            rank++;
        }

        auto scoreboard = vbox(std::move(score_rows)) | border | color(colors::BORDER);

        // ── Build info panel ──────────────────────────────────
        // Time remaining
        int mins = state_.time_remaining / 60;
        int secs = state_.time_remaining % 60;
        std::string time_str = std::to_string(mins) + ":" +
                               (secs < 10 ? "0" : "") + std::to_string(secs);

        Color latency_color = colors::LATENCY_GOOD;
        if (state_.last_rtt_us > 5000) latency_color = colors::LATENCY_BAD;
        else if (state_.last_rtt_us > 1000) latency_color = colors::LATENCY_OK;

        auto info_panel = vbox({
            text("  ══ GAME INFO ══  ") | bold | color(colors::HEADER),
            separator(),
            hbox({text(" Time: ") | dim, text(time_str) | bold | color(colors::TIMER)}),
            hbox({text(" Score: ") | dim, text(std::to_string(state_.my_score)) | bold | color(colors::SCORE)}),
            hbox({text(" Pos: ") | dim,
                  text("(" + std::to_string(state_.my_x) + "," + std::to_string(state_.my_y) + ")")}),
            separator(),
            text("  ══ LATENCY ══  ") | bold | color(colors::HEADER),
            separator(),
            hbox({text(" Tick: ") | dim, text(std::to_string(state_.server_tick))}),
            hbox({text(" Players: ") | dim, text(std::to_string(state_.player_count))}),
            separator(),
            text("  ══ CONTROLS ══  ") | bold | color(colors::HEADER),
            separator(),
            text(" W/↑  Move up") | dim,
            text(" A/←  Move left") | dim,
            text(" S/↓  Move down") | dim,
            text(" D/→  Move right") | dim,
            text(" Q    Quit") | dim,
        }) | border | color(colors::BORDER);

        // ── Build title ───────────────────────────────────────
        auto title = hbox({
            text(" ⚡ HFT Maze ") | bold | color(colors::HEADER),
            text("│") | color(colors::BORDER),
            text(" " + config_.player_name + " ") | bold | color(colors::PLAYER),
            filler(),
            text("★ = Treasure  ") | color(colors::TREASURE),
            text("◉ = You  ") | color(colors::PLAYER),
            text("● = Others ") | color(colors::OTHER),
        });

        // ── Compose layout ───────────────────────────────────
        return vbox({
            title,
            separator(),
            hbox({
                maze_element | flex,
                vbox({
                    info_panel,
                    scoreboard | flex,
                }),
            }) | flex,
        }) | border | color(colors::BORDER);
    });

    // Wrap with event handler for keyboard input
    auto component = CatchEvent(renderer, [&](Event event) {
        if (event == Event::Character('q') || event == Event::Character('Q')) {
            running_ = false;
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

    // Set up a refresh loop — 60 FPS
    std::atomic<bool> refresh_running{true};
    std::thread refresh_thread([&] {
        while (refresh_running && running_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            screen.Post(Event::Custom);
        }
    });

    screen.Loop(component);

    refresh_running = false;
    if (refresh_thread.joinable()) {
        refresh_thread.join();
    }
}

} // namespace maze::client
