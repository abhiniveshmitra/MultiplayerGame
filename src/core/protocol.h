#pragma once
// ============================================================================
// Binary Protocol v2 — Zero-copy, zero-fragmentation wire format
// ============================================================================
// - Packed fixed-size headers & POD payloads (zero heap allocations)
// - Server echoes last_ack_seq + last_client_ts_us inside every PlayerState
//   so clients get exact end-to-end RTT and authoritative reconciliation
//   without extra ACK packets
// - Max StateSnap packet = 4 + 36 + 32 * 36 = 1,192 bytes (< 1,200B MTU budget)
// ============================================================================

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace maze::proto {

inline constexpr uint8_t PROTOCOL_VERSION = 2;
inline constexpr std::size_t MAX_PLAYERS = 32;
inline constexpr std::size_t MAX_TREASURES = 3;
inline constexpr uint16_t MAX_MAZE_SIZE = 41;
inline constexpr std::size_t MAX_PACKET_BYTES = 2048;

// ── Message types ──────────────────────────────────────────────────────────
enum class MsgType : uint8_t {
    Join      = 0x01,
    Welcome   = 0x02,
    Move      = 0x03,
    StateSnap = 0x04,
    GameOver  = 0x05,
    Kick      = 0x06,
};

// ── Direction ──────────────────────────────────────────────────────────────
enum class Dir : uint8_t {
    Up    = 0,
    Down  = 1,
    Left  = 2,
    Right = 3,
    None  = 255
};

enum class TreasureKind : uint8_t {
    Gem  = 0,  // +1 pt
    Gold = 1,  // +3 pts
};

#pragma pack(push, 1)

// ── Wire format header (4 bytes) ───────────────────────────────────────────
struct MsgHeader {
    MsgType  type;
    uint8_t  flags;        // Protocol version on Join, reserved otherwise
    uint16_t payload_len;  // Bytes following this header

    MsgHeader() noexcept : type(MsgType::Join), flags(0), payload_len(0) {}
    MsgHeader(MsgType t, uint16_t len, uint8_t f = 0) noexcept
        : type(t), flags(f), payload_len(len) {}
};
static_assert(sizeof(MsgHeader) == 4, "MsgHeader must be exactly 4 bytes");

// ── Join message (client -> server, 32 bytes) ──────────────────────────────
struct JoinMsg {
    static constexpr std::size_t MAX_NAME = 31;
    char username[MAX_NAME + 1];

    JoinMsg() noexcept { std::memset(username, 0, sizeof(username)); }

    void set_name(const std::string& name) noexcept {
        const std::size_t len = std::min(name.size(), MAX_NAME);
        if (len > 0) {
            std::memcpy(username, name.data(), len);
        }
        username[len] = '\0';
    }

    [[nodiscard]] std::string get_name() const { return std::string(username); }
};
static_assert(sizeof(JoinMsg) == 32, "JoinMsg must be exactly 32 bytes");

// ── Welcome message (server -> client, 16 bytes + maze bytes) ──────────────
struct WelcomeMsg {
    uint16_t player_id = 0;
    uint16_t start_x = 0;
    uint16_t start_y = 0;
    uint16_t maze_width = 0;
    uint16_t maze_height = 0;
    uint16_t game_duration_secs = 0;
    uint16_t server_tick_rate = 0;
    uint8_t  treasure_count = 0;
    uint8_t  protocol_version = PROTOCOL_VERSION;
    // Followed by (maze_width * maze_height) bytes: 0 = walkable, non-zero = wall
};
static_assert(sizeof(WelcomeMsg) == 16, "WelcomeMsg must be exactly 16 bytes");

// ── Move message (client -> server, 16 bytes) ──────────────────────────────
struct MoveMsg {
    uint16_t player_id = 0;
    Dir      direction = Dir::None;
    uint8_t  flags = 0;
    uint32_t sequence = 0;      // Monotonic sequence number for ordering & ack
    uint64_t client_ts_us = 0;  // Echoed back for exact RTT measurement

    MoveMsg() noexcept = default;
};
static_assert(sizeof(MoveMsg) == 16, "MoveMsg must be exactly 16 bytes");

// ── Treasure state (6 bytes) ───────────────────────────────────────────────
struct TreasureState {
    uint16_t x = 0;
    uint16_t y = 0;
    uint8_t  value = 0;
    uint8_t  kind = static_cast<uint8_t>(TreasureKind::Gem);
};
static_assert(sizeof(TreasureState) == 6, "TreasureState must be exactly 6 bytes");

// ── Player state inside snapshot (36 bytes) ────────────────────────────────
struct PlayerState {
    uint16_t id = 0;
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t score = 0;
    uint32_t last_ack_seq = 0;
    uint64_t last_client_ts_us = 0;
    char     name[16] = {};
};
static_assert(sizeof(PlayerState) == 36, "PlayerState must be exactly 36 bytes");

// ── State snapshot header (server -> client, 36 bytes) ─────────────────────
struct StateSnapHeader {
    uint32_t      tick = 0;
    uint64_t      server_ts_us = 0;
    uint16_t      server_tick_proc_us = 0;  // Server tick execution time (µs)
    uint16_t      player_count = 0;
    uint16_t      time_remaining_secs = 0;
    TreasureState treasures[MAX_TREASURES]{};
    // Followed by player_count * sizeof(PlayerState) bytes
};
static_assert(sizeof(StateSnapHeader) == 36, "StateSnapHeader must be exactly 36 bytes");
static_assert(sizeof(MsgHeader) + sizeof(StateSnapHeader) + MAX_PLAYERS * sizeof(PlayerState) <= 1200,
              "Max StateSnap packet must stay under safe UDP MTU budget (1200 bytes)");

// ── Game over message (server -> client, 20 bytes) ─────────────────────────
struct GameOverMsg {
    uint16_t winner_id = 0;
    uint16_t winner_score = 0;
    char     winner_name[16] = {};
};
static_assert(sizeof(GameOverMsg) == 20, "GameOverMsg must be exactly 20 bytes");

// ── Kick message (server -> client, 64 bytes) ──────────────────────────────
struct KickMsg {
    static constexpr std::size_t MAX_REASON = 63;
    char reason[MAX_REASON + 1];

    KickMsg() noexcept { std::memset(reason, 0, sizeof(reason)); }

    void set_reason(const std::string& r) noexcept {
        const std::size_t len = std::min(r.size(), MAX_REASON);
        if (len > 0) {
            std::memcpy(reason, r.data(), len);
        }
        reason[len] = '\0';
    }
};
static_assert(sizeof(KickMsg) == 64, "KickMsg must be exactly 64 bytes");

#pragma pack(pop)

// ── Zero-allocation serialization helpers ──────────────────────────────────

template<typename PayloadT>
inline std::size_t serialize(uint8_t* buffer, MsgType type, const PayloadT& payload,
                             uint8_t flags = 0) noexcept {
    MsgHeader header(type, static_cast<uint16_t>(sizeof(PayloadT)), flags);
    std::memcpy(buffer, &header, sizeof(MsgHeader));
    std::memcpy(buffer + sizeof(MsgHeader), &payload, sizeof(PayloadT));
    return sizeof(MsgHeader) + sizeof(PayloadT);
}

inline std::size_t serialize_with_tail(uint8_t* buffer, MsgType type,
                                       const void* fixed, std::size_t fixed_len,
                                       const void* tail, std::size_t tail_len,
                                       uint8_t flags = 0) noexcept {
    const uint16_t total_payload = static_cast<uint16_t>(fixed_len + tail_len);
    MsgHeader header(type, total_payload, flags);
    std::memcpy(buffer, &header, sizeof(MsgHeader));
    std::memcpy(buffer + sizeof(MsgHeader), fixed, fixed_len);
    if (tail && tail_len > 0) {
        std::memcpy(buffer + sizeof(MsgHeader) + fixed_len, tail, tail_len);
    }
    return sizeof(MsgHeader) + fixed_len + tail_len;
}

inline const MsgHeader* parse_header(const uint8_t* data, std::size_t len) noexcept {
    if (!data || len < sizeof(MsgHeader)) return nullptr;
    return reinterpret_cast<const MsgHeader*>(data);
}

template<typename PayloadT>
inline const PayloadT* parse_payload(const uint8_t* data, std::size_t len) noexcept {
    if (!data || len < sizeof(MsgHeader) + sizeof(PayloadT)) return nullptr;
    return reinterpret_cast<const PayloadT*>(data + sizeof(MsgHeader));
}

inline const uint8_t* payload_data(const uint8_t* data) noexcept {
    return data + sizeof(MsgHeader);
}

} // namespace maze::proto
