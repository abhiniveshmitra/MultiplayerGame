#include "game_sim.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace maze::server {

namespace {

constexpr uint32_t fnv1a_byte(uint32_t hash, uint8_t b) noexcept {
    hash ^= static_cast<uint32_t>(b);
    return hash * 16777619U;
}

template<typename T>
constexpr uint32_t fnv1a_val(uint32_t hash, T v) noexcept {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        hash = fnv1a_byte(hash, static_cast<uint8_t>((static_cast<uint64_t>(v) >> (i * 8)) & 0xFFU));
    }
    return hash;
}

} // namespace

GameSim::GameSim(const SimConfig& config, core::EventJournalWriter* journal)
    : config_(config), journal_(journal) {
    config_.maze_size = std::clamp(config_.maze_size, 9, static_cast<int>(proto::MAX_MAZE_SIZE));
    if (config_.maze_size % 2 == 0) ++config_.maze_size;
    config_.tick_rate = std::clamp(config_.tick_rate, 10, 240);
    config_.game_duration = std::clamp(config_.game_duration, 1, 3600);
    config_.bot_count = std::clamp(config_.bot_count, 0, MAX_PLAYERS - 1);

    seed_ = config_.maze_seed ? config_.maze_seed : std::random_device{}();
    if (seed_ == 0) seed_ = 0xC0FFEE42U;
    rng_.seed(seed_);

    maze_width_ = config_.maze_size;
    maze_height_ = config_.maze_size;
    maze_data_ = MazeGenerator::generate(maze_width_, maze_height_, seed_, 0.35);

    const std::size_t cells = static_cast<std::size_t>(maze_width_ * maze_height_);
    bfs_queue_.assign(cells, 0);
    bfs_seen_.assign(cells, 0);
    bfs_first_dir_.assign(cells, 0);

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
}

JoinResult GameSim::apply_join(uint16_t peer_slot, uint32_t session_id,
                               const char* raw_name, std::size_t raw_name_len,
                               uint8_t protocol_version, bool bypass_version_check) {
    JoinResult res;
    if (peer_slot >= MAX_PLAYERS) {
        res.reject_reason = "Invalid peer slot";
        return res;
    }

    if (!bypass_version_check && protocol_version != proto::PROTOCOL_VERSION) {
        res.reject_reason = "Protocol version mismatch (expected v" +
                            std::to_string(proto::PROTOCOL_VERSION) + ")";
        return res;
    }

    const int existing = peer_to_slot_[peer_slot];
    if (existing >= 0 && players_[existing].session_id == session_id) {
        res.reject_reason = "Already joined";
        return res;
    }

    const int slot = find_free_slot();
    if (slot < 0) {
        res.reject_reason = "Server is full";
        return res;
    }

    const auto [sx, sy] = find_spawn_position();
    PlayerSlot& p = players_[slot];
    p.clear();
    p.active = true;
    p.is_bot = false;
    p.id = next_player_id_++;
    p.x = static_cast<uint16_t>(sx);
    p.y = static_cast<uint16_t>(sy);
    p.peer_slot = peer_slot;
    p.session_id = session_id;
    p.last_activity_tick = tick_;
    p.move_tokens_milli = TOKEN_BURST_MILLI;

    const std::size_t clean_len =
        proto::sanitize_username(p.name, sizeof(p.name), raw_name, raw_name_len);

    peer_to_slot_[peer_slot] = slot;
    ++active_player_count_;

    record_journal(core::JournalEventKind::Join,
                   static_cast<uint8_t>(peer_slot),
                   static_cast<uint16_t>(clean_len),
                   session_id, p.name, clean_len);

    res.accepted = true;
    res.welcome.player_id = p.id;
    res.welcome.start_x = p.x;
    res.welcome.start_y = p.y;
    res.welcome.maze_width = static_cast<uint16_t>(maze_width_);
    res.welcome.maze_height = static_cast<uint16_t>(maze_height_);
    res.welcome.game_duration_secs = time_remaining_secs();
    res.welcome.server_tick_rate = static_cast<uint16_t>(config_.tick_rate);
    res.welcome.treasure_count = static_cast<uint8_t>(proto::MAX_TREASURES);
    res.welcome.protocol_version = proto::PROTOCOL_VERSION;
    return res;
}

MoveResult GameSim::apply_move(uint16_t peer_slot, uint32_t session_id,
                               proto::Dir dir, uint32_t sequence, uint64_t client_ts_us,
                               bool bypass_rate_limit) {
    if (peer_slot >= MAX_PLAYERS) return MoveResult::InvalidPeer;
    const int idx = peer_to_slot_[peer_slot];
    if (idx < 0) return MoveResult::InvalidPeer;

    PlayerSlot& p = players_[idx];
    if (!p.active || p.session_id != session_id) return MoveResult::InvalidPeer;

    if (!proto::is_valid_move_dir(dir)) {
        ++invalid_moves_;
        return MoveResult::InvalidDir;
    }

    if (sequence == 0 || (p.last_seq > 0 && sequence <= p.last_seq)) {
        return MoveResult::IgnoredStale;
    }

    // Always advance ack & RTT timestamp so prediction reconciles cleanly
    p.last_seq = sequence;
    p.last_client_ts_us = client_ts_us;
    p.last_activity_tick = tick_;

    if (!bypass_rate_limit) {
        if (p.move_tokens_milli < TOKEN_COST_MILLI) {
            ++rate_limited_moves_;
            return MoveResult::RateLimited;
        }
        p.move_tokens_milli -= TOKEN_COST_MILLI;
    }

    int nx = p.x;
    int ny = p.y;
    switch (dir) {
        case proto::Dir::Up:    --ny; break;
        case proto::Dir::Down:  ++ny; break;
        case proto::Dir::Left:  --nx; break;
        case proto::Dir::Right: ++nx; break;
        default: return MoveResult::InvalidDir;
    }

    MoveResult result = MoveResult::BlockedWall;
    if (is_walkable(nx, ny)) {
        p.x = static_cast<uint16_t>(nx);
        p.y = static_cast<uint16_t>(ny);
        check_treasure_collision(p);
        result = MoveResult::Applied;
    }

    record_journal(core::JournalEventKind::Move,
                   static_cast<uint8_t>(peer_slot),
                   static_cast<uint16_t>(dir),
                   sequence);
    return result;
}

bool GameSim::apply_disconnect(uint16_t peer_slot, uint32_t session_id) {
    if (peer_slot >= MAX_PLAYERS) return false;
    const int idx = peer_to_slot_[peer_slot];
    if (idx < 0 || players_[idx].session_id != session_id) return false;

    players_[idx].clear();
    peer_to_slot_[peer_slot] = -1;
    --active_player_count_;
    record_journal(core::JournalEventKind::Disconnect,
                   static_cast<uint8_t>(peer_slot), 0, session_id);
    return true;
}

void GameSim::step_tick() {
    // Integer per-tick refill for human token-bucket rate limiters
    const int32_t refill_per_tick = TOKENS_PER_SEC_MILLI / config_.tick_rate;
    for (auto& p : players_) {
        if (!p.active || p.is_bot) continue;
        p.move_tokens_milli = std::min(TOKEN_BURST_MILLI, p.move_tokens_milli + refill_per_tick);
    }

    update_bots();
    ++tick_;
    record_journal(core::JournalEventKind::TickEnd, 0, 0, tick_);
}

void GameSim::spawn_bots() {
    static constexpr const char* BOT_NAMES[] = {
        "Bot-Alpha", "Bot-Beta", "Bot-Gamma", "Bot-Delta",
        "Bot-Vega", "Bot-Orion", "Bot-Nova", "Bot-Echo"
    };
    const uint32_t min_delay = static_cast<uint32_t>(std::max(1, config_.tick_rate / 5));
    const uint32_t max_delay = static_cast<uint32_t>(std::max(2, config_.tick_rate / 2));
    std::uniform_int_distribution<uint32_t> start_jitter(min_delay, max_delay);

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
        b.bot_next_move_tick = start_jitter(rng_);

        if (i < 8) {
            std::snprintf(b.name, sizeof(b.name), "%s", BOT_NAMES[i]);
        } else {
            std::snprintf(b.name, sizeof(b.name), "Bot-%d", i + 1);
        }
        ++active_player_count_;
    }
}

void GameSim::update_bots() {
    if (config_.bot_count == 0) return;
    for (auto& p : players_) {
        if (!p.active || !p.is_bot) continue;
        if (tick_ >= p.bot_next_move_tick) {
            step_bot(p);
        }
    }
}

proto::Dir GameSim::bfs_next_dir(int start_x, int start_y, int goal_x, int goal_y) noexcept {
    if (start_x == goal_x && start_y == goal_y) return proto::Dir::None;

    static constexpr int DX[] = {0, 0, -1, 1};
    static constexpr int DY[] = {-1, 1, 0, 0};
    static constexpr proto::Dir DIRS[] = {
        proto::Dir::Up, proto::Dir::Down, proto::Dir::Left, proto::Dir::Right
    };

    ++bfs_stamp_;
    if (bfs_stamp_ == 0) {
        std::fill(bfs_seen_.begin(), bfs_seen_.end(), 0);
        bfs_stamp_ = 1;
    }

    const int w = maze_width_;
    const int start_idx = start_y * w + start_x;
    const int goal_idx = goal_y * w + goal_x;
    bfs_seen_[start_idx] = bfs_stamp_;

    std::size_t q_head = 0;
    std::size_t q_tail = 0;

    for (int d = 0; d < 4; ++d) {
        const int nx = start_x + DX[d];
        const int ny = start_y + DY[d];
        if (!is_walkable(nx, ny)) continue;
        const int n_idx = ny * w + nx;
        if (n_idx == goal_idx) return DIRS[d];
        bfs_seen_[n_idx] = bfs_stamp_;
        bfs_first_dir_[n_idx] = static_cast<uint8_t>(d);
        bfs_queue_[q_tail++] = static_cast<int16_t>(n_idx);
    }

    while (q_head < q_tail) {
        const int cur = bfs_queue_[q_head++];
        const int cx = cur % w;
        const int cy = cur / w;
        const uint8_t first_d = bfs_first_dir_[cur];

        for (int d = 0; d < 4; ++d) {
            const int nx = cx + DX[d];
            const int ny = cy + DY[d];
            if (!is_walkable(nx, ny)) continue;
            const int n_idx = ny * w + nx;
            if (bfs_seen_[n_idx] == bfs_stamp_) continue;
            if (n_idx == goal_idx) return DIRS[first_d];
            bfs_seen_[n_idx] = bfs_stamp_;
            bfs_first_dir_[n_idx] = first_d;
            bfs_queue_[q_tail++] = static_cast<int16_t>(n_idx);
        }
    }

    return proto::Dir::None;
}

void GameSim::step_bot(PlayerSlot& bot) {
    // Pick nearest treasure (favor Gold slightly so bots contest it)
    int best_idx = 0;
    int best_metric = std::numeric_limits<int>::max();
    for (int i = 0; i < static_cast<int>(proto::MAX_TREASURES); ++i) {
        const auto& t = treasures_[i];
        const int dist = std::abs(static_cast<int>(bot.x) - t.x) +
                         std::abs(static_cast<int>(bot.y) - t.y);
        const int weighted = (t.kind == static_cast<uint8_t>(proto::TreasureKind::Gold))
            ? (dist - 3) : dist;
        if (weighted < best_metric) {
            best_metric = weighted;
            best_idx = i;
        }
    }

    const proto::Dir dir = bfs_next_dir(bot.x, bot.y, treasures_[best_idx].x, treasures_[best_idx].y);
    int nx = bot.x;
    int ny = bot.y;
    switch (dir) {
        case proto::Dir::Up:    --ny; break;
        case proto::Dir::Down:  ++ny; break;
        case proto::Dir::Left:  --nx; break;
        case proto::Dir::Right: ++nx; break;
        default: break;
    }

    if (is_walkable(nx, ny)) {
        bot.x = static_cast<uint16_t>(nx);
        bot.y = static_cast<uint16_t>(ny);
        check_treasure_collision(bot);
    }

    const uint32_t min_step = static_cast<uint32_t>(std::max(2, config_.tick_rate / 5));  // ~5 Hz
    const uint32_t max_step = std::max(min_step + 1U, static_cast<uint32_t>(config_.tick_rate / 3)); // ~3 Hz
    std::uniform_int_distribution<uint32_t> delay(min_step, max_step);
    bot.bot_next_move_tick = tick_ + delay(rng_);
}

void GameSim::check_treasure_collision(PlayerSlot& p) {
    for (std::size_t i = 0; i < proto::MAX_TREASURES; ++i) {
        if (p.x == treasures_[i].x && p.y == treasures_[i].y) {
            p.score = static_cast<uint16_t>(p.score + treasures_[i].value);
            spawn_treasure(i);
        }
    }
}

void GameSim::spawn_treasure(std::size_t idx) {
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

void GameSim::build_snapshot(proto::StateSnapHeader& out_header,
                             proto::PlayerState (&out_players)[proto::MAX_PLAYERS],
                             uint64_t server_ts_us, uint16_t tick_proc_us) const noexcept {
    out_header.tick = tick_;
    out_header.server_ts_us = server_ts_us;
    out_header.server_tick_proc_us = tick_proc_us;
    out_header.time_remaining_secs = time_remaining_secs();

    for (std::size_t i = 0; i < proto::MAX_TREASURES; ++i) {
        out_header.treasures[i] = treasures_[i];
    }

    uint16_t count = 0;
    for (const auto& slot : players_) {
        if (!slot.active) continue;
        auto& ps = out_players[count++];
        ps.id = slot.id;
        ps.x = slot.x;
        ps.y = slot.y;
        ps.score = slot.score;
        ps.last_ack_seq = slot.last_seq;
        ps.last_client_ts_us = slot.last_client_ts_us;
        std::memcpy(ps.name, slot.name, sizeof(ps.name));
    }
    out_header.player_count = count;
}

WinnerInfo GameSim::find_winner() const noexcept {
    WinnerInfo w;
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        if (players_[i].active &&
            (w.slot_index < 0 || players_[i].score > w.score)) {
            w.slot_index = i;
            w.id = players_[i].id;
            w.score = players_[i].score;
            std::memcpy(w.name, players_[i].name, sizeof(w.name));
        }
    }
    return w;
}

uint32_t GameSim::state_hash() const noexcept {
    uint32_t h = 2166136261U;
    h = fnv1a_val(h, tick_);
    for (const auto& t : treasures_) {
        h = fnv1a_val(h, t.x);
        h = fnv1a_val(h, t.y);
        h = fnv1a_val(h, t.value);
        h = fnv1a_val(h, t.kind);
    }
    for (const auto& p : players_) {
        if (!p.active) continue;
        h = fnv1a_val(h, p.id);
        h = fnv1a_val(h, p.x);
        h = fnv1a_val(h, p.y);
        h = fnv1a_val(h, p.score);
        h = fnv1a_val(h, p.last_seq);
    }
    return h;
}

void GameSim::record_journal(core::JournalEventKind kind, uint8_t slot, uint16_t aux,
                             uint32_t seq, const char* name_bytes, std::size_t name_len) {
    if (!journal_ || !journal_->is_open()) return;
    core::JournalRecord rec;
    rec.tick = tick_;
    rec.kind = static_cast<uint8_t>(kind);
    rec.slot = slot;
    rec.aux = aux;
    rec.seq = seq;
    rec.state_hash = state_hash();
    journal_->record_event(rec, name_bytes, name_len);
}

uint16_t GameSim::time_remaining_secs() const noexcept {
    const uint32_t elapsed = tick_ / static_cast<uint32_t>(config_.tick_rate);
    if (elapsed >= static_cast<uint32_t>(config_.game_duration)) return 0;
    return static_cast<uint16_t>(static_cast<uint32_t>(config_.game_duration) - elapsed);
}

bool GameSim::is_time_up() const noexcept {
    return tick_ >= static_cast<uint32_t>(config_.game_duration) *
                    static_cast<uint32_t>(config_.tick_rate);
}

bool GameSim::is_walkable(int x, int y) const noexcept {
    if (x < 0 || x >= maze_width_ || y < 0 || y >= maze_height_) return false;
    return maze_data_[static_cast<std::size_t>(y * maze_width_ + x)] == WALL_OPEN;
}

bool GameSim::is_occupied_by_treasure(int x, int y, std::size_t ignore_idx) const noexcept {
    for (std::size_t i = 0; i < proto::MAX_TREASURES; ++i) {
        if (i == ignore_idx) continue;
        if (treasures_[i].x == x && treasures_[i].y == y) return true;
    }
    return false;
}

bool GameSim::is_occupied_by_player(int x, int y) const noexcept {
    for (const auto& p : players_) {
        if (p.active && p.x == x && p.y == y) return true;
    }
    return false;
}

int GameSim::find_free_slot() const noexcept {
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        if (!players_[i].active) return i;
    }
    return -1;
}

std::pair<int, int> GameSim::find_spawn_position() {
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
