#pragma once
// ============================================================================
// Binary Protocol — Zero-copy game message format
// ============================================================================
// Hand-rolled instead of FlatBuffers for portfolio demonstrability.
// Fixed-size headers, POD structs — deserialization is a reinterpret_cast.
// No heap allocations. No string parsing. Just raw bytes.
//
// HFT style: the FASTEST serialization is no serialization at all.
// ============================================================================

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <array>
#include <string>
#include <vector>

namespace maze::proto {

// ── Message types ──────────────────────────────────────────────────────────
enum class MsgType : uint8_t {
    Join        = 0x01,
    Welcome     = 0x02,
    Move        = 0x03,
    StateSnap   = 0x04,
    GameOver    = 0x05,
    Kick        = 0x06,
};

// ── Direction ──────────────────────────────────────────────────────────────
enum class Dir : uint8_t {
    Up    = 0,
    Down  = 1,
    Left  = 2,
    Right = 3,
    None  = 255
};

// ── Wire format header ────────────────────────────────────────────────────
// Every message starts with this 4-byte header.
#pragma pack(push, 1)

struct MsgHeader {
    MsgType type;
    uint8_t  flags;      // Reserved for future use (reliability bits, etc.)
    uint16_t payload_len; // Bytes following this header

    MsgHeader() : type(MsgType::Join), flags(0), payload_len(0) {}
    MsgHeader(MsgType t, uint16_t len) : type(t), flags(0), payload_len(len) {}
};
static_assert(sizeof(MsgHeader) == 4, "MsgHeader must be exactly 4 bytes");

// ── Join message (client → server) ───────────────────────────────────────
struct JoinMsg {
    static constexpr std::size_t MAX_NAME = 31;
    char username[MAX_NAME + 1]; // null-terminated, 32 bytes

    JoinMsg() { std::memset(username, 0, sizeof(username)); }

    void set_name(const std::string& name) {
        std::size_t len = std::min(name.size(), MAX_NAME);
        std::memcpy(username, name.c_str(), len);
        username[len] = '\0';
    }

    [[nodiscard]] std::string get_name() const { return std::string(username); }
};
static_assert(sizeof(JoinMsg) == 32, "JoinMsg must be exactly 32 bytes");

// ── Welcome message (server → client) ────────────────────────────────────
constexpr uint16_t MAX_MAZE_SIZE = 41;  // Max maze dimension

struct WelcomeMsg {
    uint16_t player_id;
    uint16_t start_x;
    uint16_t start_y;
    uint16_t maze_width;
    uint16_t maze_height;
    uint16_t treasure_x;
    uint16_t treasure_y;
    uint16_t game_duration_secs;
    // Followed by maze data: (maze_width * maze_height) bytes
    // Each byte = wall bitmask (bit 0=N, 1=S, 2=E, 3=W)
};

// ── Move message (client → server) ───────────────────────────────────────
struct MoveMsg {
    uint16_t player_id;
    Dir      direction;
    uint8_t  padding;
    uint32_t sequence;       // Monotonic sequence number for ordering
    uint64_t client_ts_us;   // Client timestamp for RTT measurement

    MoveMsg() : player_id(0), direction(Dir::None), padding(0),
                sequence(0), client_ts_us(0) {}
};
static_assert(sizeof(MoveMsg) == 16, "MoveMsg must be exactly 16 bytes");

// ── Player state (part of snapshot) ──────────────────────────────────────
struct PlayerState {
    uint16_t id;
    uint16_t x;
    uint16_t y;
    uint16_t score;
    char     name[16]; // Truncated name for scoreboard display
};
static_assert(sizeof(PlayerState) == 24, "PlayerState must be exactly 24 bytes");

// ── State snapshot header (server → client) ──────────────────────────────
struct StateSnapHeader {
    uint32_t tick;
    uint64_t server_ts_us;    // Server timestamp
    uint16_t player_count;
    uint16_t treasure_x;
    uint16_t treasure_y;
    uint16_t time_remaining_secs;
    // Followed by player_count * sizeof(PlayerState) bytes
};

// ── Game over message (server → client) ──────────────────────────────────
struct GameOverMsg {
    uint16_t winner_id;
    uint16_t winner_score;
    char     winner_name[16];
};

// ── Kick message (server → client) ──────────────────────────────────────
struct KickMsg {
    static constexpr std::size_t MAX_REASON = 63;
    char reason[MAX_REASON + 1];

    KickMsg() { std::memset(reason, 0, sizeof(reason)); }

    void set_reason(const std::string& r) {
        std::size_t len = std::min(r.size(), MAX_REASON);
        std::memcpy(reason, r.c_str(), len);
        reason[len] = '\0';
    }
};

#pragma pack(pop)

// ── Serialization helpers ────────────────────────────────────────────────
// These operate on pre-allocated buffers — no heap allocation.

/// Write a complete message into a buffer. Returns total bytes written.
/// Buffer must be large enough (caller's responsibility).
template<typename PayloadT>
inline std::size_t serialize(uint8_t* buffer, MsgType type, const PayloadT& payload) {
    MsgHeader header(type, static_cast<uint16_t>(sizeof(PayloadT)));
    std::memcpy(buffer, &header, sizeof(MsgHeader));
    std::memcpy(buffer + sizeof(MsgHeader), &payload, sizeof(PayloadT));
    return sizeof(MsgHeader) + sizeof(PayloadT);
}

/// Serialize a variable-length message (header + fixed part + variable data).
inline std::size_t serialize_with_tail(uint8_t* buffer, MsgType type,
                                        const void* fixed, std::size_t fixed_len,
                                        const void* tail, std::size_t tail_len) {
    uint16_t total_payload = static_cast<uint16_t>(fixed_len + tail_len);
    MsgHeader header(type, total_payload);
    std::memcpy(buffer, &header, sizeof(MsgHeader));
    std::memcpy(buffer + sizeof(MsgHeader), fixed, fixed_len);
    if (tail && tail_len > 0) {
        std::memcpy(buffer + sizeof(MsgHeader) + fixed_len, tail, tail_len);
    }
    return sizeof(MsgHeader) + fixed_len + tail_len;
}

/// Parse the header from a raw buffer. Returns nullptr if buffer too small.
inline const MsgHeader* parse_header(const uint8_t* data, std::size_t len) {
    if (len < sizeof(MsgHeader)) return nullptr;
    return reinterpret_cast<const MsgHeader*>(data);
}

/// Get the payload pointer — just a cast, zero-copy.
template<typename PayloadT>
inline const PayloadT* parse_payload(const uint8_t* data, std::size_t len) {
    if (len < sizeof(MsgHeader) + sizeof(PayloadT)) return nullptr;
    return reinterpret_cast<const PayloadT*>(data + sizeof(MsgHeader));
}

/// Get raw payload pointer and length.
inline const uint8_t* payload_data(const uint8_t* data) {
    return data + sizeof(MsgHeader);
}

} // namespace maze::proto
