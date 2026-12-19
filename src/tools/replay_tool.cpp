// ============================================================================
// maze_replay — Deterministic Event Journal Verifier
// ============================================================================

#include "core/journal.h"
#include "server/game_sim.h"

#include <array>
#include <iomanip>
#include <iostream>
#include <string>

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cerr << "Usage: " << argv[0] << " <journal_file>\n";
        return 1;
    }

    const std::string path = argv[1];
    maze::core::EventJournalReader reader;
    maze::core::JournalHeader hdr{};
    if (!reader.open(path, hdr)) {
        std::cerr << "[REPLAY] Failed to open or validate journal: " << path << '\n';
        return 1;
    }

    maze::server::SimConfig cfg;
    cfg.maze_seed = hdr.maze_seed;
    cfg.maze_size = hdr.maze_size;
    cfg.tick_rate = hdr.tick_rate;
    cfg.bot_count = hdr.bot_count;
    cfg.game_duration = hdr.game_duration;

    maze::server::GameSim sim(cfg);
    std::array<uint32_t, maze::proto::MAX_PLAYERS> active_sessions{};
    maze::core::JournalRecord rec{};
    std::string name;
    uint64_t events_verified = 0;

    while (reader.read_next(rec, name)) {
        if (rec.slot >= maze::proto::MAX_PLAYERS) {
            std::cerr << "[REPLAY] Corrupt slot index in journal record #" << events_verified << '\n';
            return 2;
        }
        const auto kind = static_cast<maze::core::JournalEventKind>(rec.kind);
        switch (kind) {
            case maze::core::JournalEventKind::Join:
                active_sessions[rec.slot] = rec.seq;
                (void)sim.apply_join(rec.slot, rec.seq, name.data(), name.size(),
                                     maze::proto::PROTOCOL_VERSION);
                break;
            case maze::core::JournalEventKind::Move:
                (void)sim.apply_move(rec.slot, active_sessions[rec.slot],
                                     static_cast<maze::proto::Dir>(rec.aux),
                                     rec.seq, 0, true);
                break;
            case maze::core::JournalEventKind::Disconnect:
                (void)sim.apply_disconnect(rec.slot, rec.seq);
                active_sessions[rec.slot] = 0;
                break;
            case maze::core::JournalEventKind::TickEnd:
                sim.step_tick();
                break;
        }

        const uint32_t actual_hash = sim.state_hash();
        if (actual_hash != rec.state_hash) {
            std::cerr << "[DIVERGENCE] Record #" << events_verified
                      << " (tick " << rec.tick << ", kind " << static_cast<int>(rec.kind)
                      << "): expected hash 0x" << std::hex << std::setw(8) << std::setfill('0')
                      << rec.state_hash << ", got 0x" << actual_hash << std::dec << '\n';
            return 2;
        }
        ++events_verified;
    }

    const auto winner = sim.find_winner();
    std::cout << "[REPLAY] BIT-EXACT MATCH across " << events_verified
              << " records (" << sim.tick() << " ticks, seed " << hdr.maze_seed << ")\n"
              << "[REPLAY] Final state hash: 0x" << std::hex << std::setw(8) << std::setfill('0')
              << sim.state_hash() << std::dec << std::setfill(' ')
              << " | Winner: " << (winner.slot_index >= 0 ? winner.name : "Nobody")
              << " (score " << winner.score << ")\n";
    return 0;
}
