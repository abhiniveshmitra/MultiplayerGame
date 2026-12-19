#pragma once
// ============================================================================
// Binary Protocol v2 — Zero-copy, zero-fragmentation, hardened wire format
// ============================================================================
// - Little-endian enforced via static_assert (C++20 <bit>)
// - Packed fixed-size headers & POD payloads (zero heap allocations)
// - parse_payload_strict() verifies exact payload_len match against packet size
// - sanitize_username() strips ANSI escape sequences & non-printable bytes
// - Max StateSnap packet = 4 + 36 + 32 * 36 = 1,192 bytes (< 1,200B MTU budget)
// ============================================================================

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace maze::proto {

static_assert(std::endian::native == std::endian::little,
              "Wire protocol v2 requires a little-endian host (or explicit byte-swapping)");

inline constexpr uint8_t PROTOCOL_VERSION = 2;
inline constexpr std::size_t MAX_PLAYERS = 32;
inline constexpr std::size_t MAX_TREASURES = 3;
inline constexpr uint16_t MAX_MAZE_SIZE = 41;
inline constexpr std::size_t MAX_PACKET_BYTES = 2048;

enum class MsgType : uint8_t {
    Join      = 0x01,
    Welcome   = 0x02,
    Move      = 0x03,
    StateSnap = 0x04,
    GameOver  = 0x05,
    Kick      = 0x06,
};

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

inline bool is_valid_move_dir(Dir d) noexcept {
    return d == Dir::Up || d == Dir::Down || d == Dir::Left || d == Dir::Right;
}

/// Sanitize an untrusted username to printable ASCII (blocks ANSI terminal
/// escape injection, newlines, and control bytes). Null-terminates `dst`.
/// Falls back to "Player" if empty after sanitization.
inline std::size_t sanitize_username(char* dst, std::size_t dst_cap,
                                     const char* src, std::size_t src_len) noexcept {
    if (!dst || dst_cap == 0) return 0;
    const std::size_t max_out = dst_cap - 1;
    std::size_t out_len = 0;
    bool in_escape = false;

    for (std::size_t i = 0; i < src_len && out_len < max_out; ++i) {
        const auto ch = static_cast<unsigned char>(src[i]);
        if (ch == 0) break;
        if (in_escape) {
            // Skip CSI/escape sequence terminator (ASCII letter)
            if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
                in_escape = false;
            }
            continue;
        }
        if (ch == 0x1B) {  // ESC
            in_escape = true;
            continue;
        }
        if (ch >= 0x20 && ch <= 0x7E) {
            // Trim leading spaces
            if (out_len == 0 && ch == ' ') continue;
            dst[out_len++] = static_cast<char>(ch);
        }
    }

    // Trim trailing spaces
    while (out_len > 0 && dst[out_len - 1] == ' ') {
        --out_len;
    }

    if (out_len == 0) {
        static constexpr char FALLBACK[] = "Player";
        const std::size_t fb_len = std::min(sizeof(FALLBACK) - 1, max_out);
        std::memcpy(dst, FALLBACK, fb_len);
        out_len = fb_len;
    }

    dst[out_len] = '\0';
    return out_len;
}

#pragma pack(push, 1)

struct MsgHeader {
    MsgType  type;
    uint8_t  flags;        // Protocol version on Join, reserved otherwise
    uint16_t payload_len;  // Exact byte count following this header

    MsgHeader() noexcept : type(MsgType::Join), flags(0), payload_len(0) {}
    MsgHeader(MsgType t, uint16_t len, uint8_t f = 0) noexcept
        : type(t), flags(f), payload_len(len) {}
};
static_assert(sizeof(MsgHeader) == 4, "MsgHeader must be exactly 4 bytes");

struct JoinMsg {
    static constexpr std::size_t MAX_NAME = 31;
    char username[MAX_NAME + 1];

    JoinMsg() noexcept { std::memset(username, 0, sizeof(username)); }

    void set_name(const std::string& name) noexcept {
        const std::size_t len = std::min(name.size(), MAX_NAME);
        std::memset(username, 0, sizeof(username));
        if (len > 0) {
            std::memcpy(username, name.data(), len);
        }
    }

    [[nodiscard]] std::string get_name() const {
        std::size_t n = 0;
        while (n <= MAX_NAME && username[n] != '\0') ++n;
        return std::string(username, n);
    }
};
static_assert(sizeof(JoinMsg) == 32, "JoinMsg must be exactly 32 bytes");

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
};
static_assert(sizeof(WelcomeMsg) == 16, "WelcomeMsg must be exactly 16 bytes");

struct MoveMsg {
    uint64_t client_ts_us = 0;  // offset 0 (8-byte aligned)
    uint32_t sequence = 0;      // offset 8 (4-byte aligned)
    uint16_t player_id = 0;     // offset 12 (2-byte aligned)
    Dir      direction = Dir::None;
    uint8_t  flags = 0;

    MoveMsg() noexcept = default;
};
static_assert(sizeof(MoveMsg) == 16, "MoveMsg must be exactly 16 bytes");

struct TreasureState {
    uint16_t x = 0;
    uint16_t y = 0;
    uint8_t  value = 0;
    uint8_t  kind = static_cast<uint8_t>(TreasureKind::Gem);
};
static_assert(sizeof(TreasureState) == 6, "TreasureState must be exactly 6 bytes");

struct PlayerState {
    uint64_t last_client_ts_us = 0;  // offset 0 (8-byte aligned)
    uint32_t last_ack_seq = 0;       // offset 8 (4-byte aligned)
    uint16_t id = 0;                 // offset 12
    uint16_t x = 0;                  // offset 14
    uint16_t y = 0;                  // offset 16
    uint16_t score = 0;              // offset 18
    char     name[16] = {};          // offset 20
};
static_assert(sizeof(PlayerState) == 36, "PlayerState must be exactly 36 bytes");

struct StateSnapHeader {
    uint64_t      server_ts_us = 0;         // offset 0 (8-byte aligned)
    uint32_t      tick = 0;                 // offset 8 (4-byte aligned)
    uint16_t      server_tick_proc_us = 0;  // offset 12
    uint16_t      player_count = 0;         // offset 14
    uint16_t      time_remaining_secs = 0;  // offset 16
    TreasureState treasures[MAX_TREASURES]{}; // offset 18
};
static_assert(sizeof(StateSnapHeader) == 36, "StateSnapHeader must be exactly 36 bytes");
static_assert(sizeof(MsgHeader) + sizeof(StateSnapHeader) + MAX_PLAYERS * sizeof(PlayerState) <= 1200,
              "Max StateSnap packet must stay under safe UDP MTU budget (1200 bytes)");

struct GameOverMsg {
    uint16_t winner_id = 0;
    uint16_t winner_score = 0;
    char     winner_name[16] = {};
};
static_assert(sizeof(GameOverMsg) == 20, "GameOverMsg must be exactly 20 bytes");

struct KickMsg {
    static constexpr std::size_t MAX_REASON = 63;
    char reason[MAX_REASON + 1];

    KickMsg() noexcept { std::memset(reason, 0, sizeof(reason)); }

    void set_reason(const std::string& r) noexcept {
        std::memset(reason, 0, sizeof(reason));
        const std::size_t len = std::min(r.size(), MAX_REASON);
        if (len > 0) {
            std::memcpy(reason, r.data(), len);
        }
    }
};
static_assert(sizeof(KickMsg) == 64, "KickMsg must be exactly 64 bytes");

#pragma pack(pop)

// ── Zero-allocation serialization & strict parsing ─────────────────────────

template<typename PayloadT>
inline std::size_t serialize(uint8_t* buffer, MsgType type, const PayloadT& payload,
                             uint8_t flags = 0) noexcept {
    MsgHeader header(type, static_cast<uint16_t>(sizeof(PayloadT)), flags);
    std::memcpy(buffer, &header, sizeof(MsgHeader));
    std::memcpy(buffer + sizeof(MsgHeader), static_cast<const void*>(&payload), sizeof(PayloadT));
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

/// Validates that buffer matches `header->payload_len` exactly AND fits PayloadT.
template<typename PayloadT>
inline const PayloadT* parse_payload_strict(const uint8_t* data, std::size_t len) noexcept {
    const auto* header = parse_header(data, len);
    if (!header) return nullptr;
    if (static_cast<std::size_t>(header->payload_len) != len - sizeof(MsgHeader)) return nullptr;
    if (header->payload_len < sizeof(PayloadT)) return nullptr;
    return reinterpret_cast<const PayloadT*>(data + sizeof(MsgHeader));
}

/// Exact fixed-size message validation (header->payload_len == sizeof(PayloadT)).
template<typename PayloadT>
inline const PayloadT* parse_payload_exact(const uint8_t* data, std::size_t len) noexcept {
    const auto* header = parse_header(data, len);
    if (!header) return nullptr;
    if (header->payload_len != sizeof(PayloadT)) return nullptr;
    if (len != sizeof(MsgHeader) + sizeof(PayloadT)) return nullptr;
    return reinterpret_cast<const PayloadT*>(data + sizeof(MsgHeader));
}

/// Safe aligned copy from wire buffer (validates exact header payload_len).
template<typename PayloadT>
inline bool read_payload_exact(const uint8_t* data, std::size_t len, PayloadT& out) noexcept {
    const auto* header = parse_header(data, len);
    if (!header) return false;
    if (header->payload_len != sizeof(PayloadT)) return false;
    if (len != sizeof(MsgHeader) + sizeof(PayloadT)) return false;
    std::memcpy(static_cast<void*>(&out), data + sizeof(MsgHeader), sizeof(PayloadT));
    return true;
}

/// Safe aligned copy for variable-tail messages (validates header payload_len == body length).
template<typename PayloadT>
inline bool read_payload_strict(const uint8_t* data, std::size_t len, PayloadT& out) noexcept {
    const auto* header = parse_header(data, len);
    if (!header) return false;
    if (static_cast<std::size_t>(header->payload_len) != len - sizeof(MsgHeader)) return false;
    if (header->payload_len < sizeof(PayloadT)) return false;
    std::memcpy(static_cast<void*>(&out), data + sizeof(MsgHeader), sizeof(PayloadT));
    return true;
}

template<typename PayloadT>
inline const PayloadT* parse_payload(const uint8_t* data, std::size_t len) noexcept {
    return parse_payload_strict<PayloadT>(data, len);
}

inline const uint8_t* payload_data(const uint8_t* data) noexcept {
    return data + sizeof(MsgHeader);
}

} // namespace maze::proto
