#pragma once
// ============================================================================
// GameSim — Pure Deterministic Simulation Core (Zero Networking / Zero Threads)
// ============================================================================
// Completely decoupled from ENet and OS clocks so it can be:
//   - Unit-tested directly in milliseconds
//   - Fuzzed safely with libFuzzer
//   - Recorded to a binary EventJournal and replayed bit-for-bit via maze_replay
//
// Features:
//   - Flat cache-friendly arrays (no unordered_map)
//   - Integer fixed-point token-bucket move rate limiter (anti-flood/teleport)
//   - ANSI-safe username sanitization
//   - Zero-alloc flat-array BFS bot AI (tick-deterministic)
//   - Rolling FNV-1a state checksum
// ============================================================================

#include <array>
#include <cstdint>
#include <cstring>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "core/journal.h"
#include "core/protocol.h"
#include "server/maze_generator.h"

namespace maze::server {

constexpr int MAX_PLAYERS = static_cast<int>(proto::MAX_PLAYERS);
constexpr int DEFAULT_MAZE_SIZE = 21;
constexpr int DEFAULT_TICK_RATE = 64;
constexpr int DEFAULT_GAME_DURATION = 120;

struct SimConfig {
    int maze_size = DEFAULT_MAZE_SIZE;
    int tick_rate = DEFAULT_TICK_RATE;
    int game_duration = DEFAULT_GAME_DURATION;
    uint32_t maze_seed = 0;   // 0 = pick concrete random seed at construction
    int bot_count = 0;
};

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
    uint32_t last_activity_tick = 0;
    uint32_t bot_next_move_tick = 0;
    int32_t move_tokens_milli = 0;  // 1000 milli-tokens = 1 allowed move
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
        last_activity_tick = 0;
        bot_next_move_tick = 0;
        move_tokens_milli = 0;
        std::memset(name, 0, sizeof(name));
    }
};

struct JoinResult {
    bool accepted = false;
    proto::WelcomeMsg welcome{};
    std::string reject_reason;
};

enum class MoveResult : uint8_t {
    Applied,
    BlockedWall,
    RateLimited,
    IgnoredStale,
    InvalidPeer,
    InvalidDir,
};

struct WinnerInfo {
    int slot_index = -1;
    uint16_t id = 0;
    uint16_t score = 0;
    char name[16]{};
};

class GameSim {
public:
    static constexpr int32_t TOKEN_COST_MILLI = 1000;
    static constexpr int32_t TOKEN_BURST_MILLI = 8000;     // 8 instant moves burst
    static constexpr int32_t TOKENS_PER_SEC_MILLI = 20000; // 20 moves/sec sustained

    explicit GameSim(const SimConfig& config, core::EventJournalWriter* journal = nullptr);

    void attach_journal(core::EventJournalWriter* journal) noexcept { journal_ = journal; }

    /// Process a Join request. Validates protocol version and sanitizes username.
    JoinResult apply_join(uint16_t peer_slot, uint32_t session_id,
                          const char* raw_name, std::size_t raw_name_len,
                          uint8_t protocol_version, bool bypass_version_check = false);

    /// Process a Move request. Validates ordering, dir enum, rate limit, and walls.
    MoveResult apply_move(uint16_t peer_slot, uint32_t session_id,
                          proto::Dir dir, uint32_t sequence, uint64_t client_ts_us,
                          bool bypass_rate_limit = false);

    /// Process a peer disconnect.
    bool apply_disconnect(uint16_t peer_slot, uint32_t session_id);

    /// Advance one deterministic simulation tick (refills rate tokens, steps bots,
    /// increments tick counter, records TickEnd hash if journal attached).
    void step_tick();

    /// Check inactivity using tick delta (30s equivalent). Calls `on_kick` for each kicked peer.
    template<typename KickFn>
    void check_inactivity(KickFn&& on_kick) {
        const uint32_t timeout_ticks = static_cast<uint32_t>(config_.tick_rate) * 30U;
        for (int i = 0; i < MAX_PLAYERS; ++i) {
            auto& p = players_[i];
            if (!p.active || p.is_bot) continue;
            if (tick_ > p.last_activity_tick && (tick_ - p.last_activity_tick) > timeout_ticks) {
                const uint16_t peer_slot = p.peer_slot;
                const uint32_t session_id = p.session_id;
                peer_to_slot_[peer_slot] = -1;
                p.clear();
                --active_player_count_;
                record_journal(core::JournalEventKind::Disconnect,
                               static_cast<uint8_t>(peer_slot), 0, session_id);
                on_kick(peer_slot, session_id);
            }
        }
    }

    /// Fill snapshot header and player array from current authoritative state.
    void build_snapshot(proto::StateSnapHeader& out_header,
                        proto::PlayerState (&out_players)[proto::MAX_PLAYERS],
                        uint64_t server_ts_us, uint16_t tick_proc_us) const noexcept;

    [[nodiscard]] WinnerInfo find_winner() const noexcept;
    [[nodiscard]] uint32_t state_hash() const noexcept;

    [[nodiscard]] const SimConfig& config() const noexcept { return config_; }
    [[nodiscard]] uint32_t resolved_seed() const noexcept { return seed_; }
    [[nodiscard]] uint32_t tick() const noexcept { return tick_; }
    [[nodiscard]] int maze_width() const noexcept { return maze_width_; }
    [[nodiscard]] int maze_height() const noexcept { return maze_height_; }
    [[nodiscard]] const std::vector<uint8_t>& maze_data() const noexcept { return maze_data_; }
    [[nodiscard]] int active_player_count() const noexcept { return active_player_count_; }
    [[nodiscard]] const std::array<PlayerSlot, MAX_PLAYERS>& players() const noexcept { return players_; }
    [[nodiscard]] const std::array<proto::TreasureState, proto::MAX_TREASURES>& treasures() const noexcept { return treasures_; }
    [[nodiscard]] uint64_t rate_limited_moves() const noexcept { return rate_limited_moves_; }
    [[nodiscard]] uint64_t invalid_moves() const noexcept { return invalid_moves_; }
    [[nodiscard]] bool is_walkable(int x, int y) const noexcept;
    [[nodiscard]] uint16_t time_remaining_secs() const noexcept;
    [[nodiscard]] bool is_time_up() const noexcept;

private:
    void spawn_bots();
    void update_bots();
    void step_bot(PlayerSlot& bot);
    proto::Dir bfs_next_dir(int start_x, int start_y, int goal_x, int goal_y) noexcept;
    void check_treasure_collision(PlayerSlot& p);
    void spawn_treasure(std::size_t idx);
    void record_journal(core::JournalEventKind kind, uint8_t slot, uint16_t aux,
                        uint32_t seq, const char* name_bytes = nullptr,
                        std::size_t name_len = 0);

    [[nodiscard]] bool is_occupied_by_treasure(int x, int y, std::size_t ignore_idx) const noexcept;
    [[nodiscard]] bool is_occupied_by_player(int x, int y) const noexcept;
    [[nodiscard]] int find_free_slot() const noexcept;
    std::pair<int, int> find_spawn_position();

    SimConfig config_;
    uint32_t seed_ = 0;
    std::mt19937 rng_;
    core::EventJournalWriter* journal_ = nullptr;

    std::array<PlayerSlot, MAX_PLAYERS> players_{};
    std::array<int, MAX_PLAYERS> peer_to_slot_{};
    std::array<proto::TreasureState, proto::MAX_TREASURES> treasures_{};
    int active_player_count_ = 0;
    uint16_t next_player_id_ = 1;

    std::vector<uint8_t> maze_data_;
    int maze_width_ = 0;
    int maze_height_ = 0;

    // Pre-allocated zero-alloc BFS scratch buffers (reused across every bot step)
    std::vector<int16_t> bfs_queue_;
    std::vector<uint32_t> bfs_seen_;
    std::vector<uint8_t> bfs_first_dir_;
    uint32_t bfs_stamp_ = 1;

    uint32_t tick_ = 0;
    uint64_t rate_limited_moves_ = 0;
    uint64_t invalid_moves_ = 0;
};

} // namespace maze::server
