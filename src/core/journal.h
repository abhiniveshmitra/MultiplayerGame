#pragma once
// ============================================================================
// Deterministic Binary Event Journal — Match Recording & Bit-Exact Replay
// ============================================================================
// Every accepted simulation event (Join, Move, Disconnect) is buffered into a
// pre-allocated 64 KB staging buffer along with the rolling FNV-1a state hash
// after applying it. `maze_replay` replays the journal through GameSim and
// asserts bit-exact hash equivalence at every single record.
// ============================================================================

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace maze::core {

inline constexpr uint32_t JOURNAL_MAGIC = 0x4A475A4DU;  // "MZGJ" little-endian
inline constexpr uint32_t JOURNAL_VERSION = 1;

enum class JournalEventKind : uint8_t {
    Join       = 1,
    Move       = 2,
    Disconnect = 3,
    TickEnd    = 4,
};

#pragma pack(push, 1)

struct JournalHeader {
    uint32_t magic = JOURNAL_MAGIC;
    uint32_t version = JOURNAL_VERSION;
    uint32_t maze_seed = 0;
    uint16_t maze_size = 0;
    uint16_t tick_rate = 0;
    uint16_t bot_count = 0;
    uint16_t game_duration = 0;
    uint32_t reserved = 0;
};
static_assert(sizeof(JournalHeader) == 24, "JournalHeader must be 24 bytes");

struct JournalRecord {
    uint32_t tick = 0;
    uint8_t  kind = 0;
    uint8_t  slot = 0;
    uint16_t aux = 0;         // Move dir, Join name byte len, or 0
    uint32_t seq = 0;         // Move seq or session_id
    uint32_t state_hash = 0;  // Rolling FNV-1a checksum after event/tick
};
static_assert(sizeof(JournalRecord) == 16, "JournalRecord must be 16 bytes");

#pragma pack(pop)

class EventJournalWriter {
public:
    EventJournalWriter() = default;
    ~EventJournalWriter() { close(); }

    EventJournalWriter(const EventJournalWriter&) = delete;
    EventJournalWriter& operator=(const EventJournalWriter&) = delete;

    bool open(const std::string& path, const JournalHeader& header) {
        close();
        file_ = std::fopen(path.c_str(), "wb");
        if (!file_) return false;
        buf_.reserve(65536);
        append_raw(&header, sizeof(header));
        return flush();
    }

    [[nodiscard]] bool is_open() const noexcept { return file_ != nullptr; }

    void record_event(const JournalRecord& rec, const char* name_bytes = nullptr,
                      std::size_t name_len = 0) {
        if (!file_) return;
        if (buf_.size() + sizeof(rec) + name_len > 65536) {
            flush();
        }
        append_raw(&rec, sizeof(rec));
        if (name_bytes && name_len > 0) {
            append_raw(name_bytes, name_len);
        }
        ++records_written_;
    }

    bool flush() {
        if (!file_) return false;
        if (buf_.empty()) return true;
        const std::size_t written = std::fwrite(buf_.data(), 1, buf_.size(), file_);
        buf_.clear();
        return written > 0;
    }

    void close() {
        if (file_) {
            flush();
            std::fclose(file_);
            file_ = nullptr;
        }
    }

    [[nodiscard]] uint64_t records_written() const noexcept { return records_written_; }

private:
    void append_raw(const void* data, std::size_t len) {
        const auto* p = static_cast<const uint8_t*>(data);
        buf_.insert(buf_.end(), p, p + len);
    }

    std::FILE* file_ = nullptr;
    std::vector<uint8_t> buf_;
    uint64_t records_written_ = 0;
};

class EventJournalReader {
public:
    EventJournalReader() = default;
    ~EventJournalReader() { close(); }

    bool open(const std::string& path, JournalHeader& out_header) {
        close();
        file_ = std::fopen(path.c_str(), "rb");
        if (!file_) return false;
        if (std::fread(&out_header, sizeof(out_header), 1, file_) != 1) {
            close();
            return false;
        }
        if (out_header.magic != JOURNAL_MAGIC || out_header.version != JOURNAL_VERSION) {
            close();
            return false;
        }
        return true;
    }

    bool read_next(JournalRecord& out_rec, std::string& out_name) {
        out_name.clear();
        if (!file_) return false;
        if (std::fread(&out_rec, sizeof(out_rec), 1, file_) != 1) {
            return false;
        }
        if (static_cast<JournalEventKind>(out_rec.kind) == JournalEventKind::Join &&
            out_rec.aux > 0) {
            if (out_rec.aux > 64) return false;
            out_name.resize(out_rec.aux);
            if (std::fread(out_name.data(), 1, out_rec.aux, file_) != out_rec.aux) {
                return false;
            }
        }
        return true;
    }

    void close() {
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
        }
    }

private:
    std::FILE* file_ = nullptr;
};

} // namespace maze::core
