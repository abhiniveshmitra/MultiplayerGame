#include <gtest/gtest.h>
#include "core/journal.h"
#include "server/game_sim.h"
#include <array>
#include <cstdio>
#include <string>

using namespace maze::server;
using namespace maze::proto;

TEST(GameSim, VersionCheckAndNameSanitization) {
    SimConfig cfg{15, 64, 60, 12345, 0};
    GameSim sim(cfg);

    // Wrong version rejected
    const auto bad = sim.apply_join(0, 1, "Alice", 5, PROTOCOL_VERSION + 1);
    EXPECT_FALSE(bad.accepted);

    // Valid version accepted & ANSI escapes stripped
    const std::string dirty = "\x1b[31mBob\x1b[0m\t";
    const auto ok = sim.apply_join(0, 1, dirty.data(), dirty.size(), PROTOCOL_VERSION);
    EXPECT_TRUE(ok.accepted);
    EXPECT_STREQ(sim.players()[0].name, "Bob");
}

TEST(GameSim, TokenBucketBlocksMoveFlood) {
    SimConfig cfg{15, 64, 60, 777, 0};
    GameSim sim(cfg);

    const auto joined = sim.apply_join(0, 1, "Flooder", 7, PROTOCOL_VERSION);
    ASSERT_TRUE(joined.accepted);

    int rate_limited = 0;
    for (uint32_t seq = 1; seq <= 30; ++seq) {
        if (sim.apply_move(0, 1, Dir::Right, seq, seq * 10) == MoveResult::RateLimited) {
            ++rate_limited;
        }
    }
    EXPECT_GT(rate_limited, 0);
    EXPECT_EQ(sim.rate_limited_moves(), static_cast<uint64_t>(rate_limited));

    // After advancing ticks, tokens refill and moves work again
    for (int t = 0; t < 16; ++t) sim.step_tick();
    EXPECT_NE(sim.apply_move(0, 1, Dir::Left, 31, 9999), MoveResult::RateLimited);
}

TEST(GameSim, BFSBotsCollectTreasureDeterministically) {
    SimConfig cfg{15, 64, 60, 4242, 3};
    GameSim sim_a(cfg);
    GameSim sim_b(cfg);

    for (int t = 0; t < 320; ++t) {
        sim_a.step_tick();
        sim_b.step_tick();
    }

    EXPECT_EQ(sim_a.state_hash(), sim_b.state_hash());
    const auto winner = sim_a.find_winner();
    EXPECT_GT(winner.score, 0u);
}

TEST(GameSim, JournalRecordAndBitExactReplay) {
    const std::string path = "test_journal_tmp.bin";
    std::remove(path.c_str());

    SimConfig cfg{15, 64, 60, 9999, 2};
    uint32_t expected_final_hash = 0;

    {
        maze::core::EventJournalWriter writer;
        maze::core::JournalHeader hdr;
        hdr.maze_seed = cfg.maze_seed;
        hdr.maze_size = static_cast<uint16_t>(cfg.maze_size);
        hdr.tick_rate = static_cast<uint16_t>(cfg.tick_rate);
        hdr.bot_count = static_cast<uint16_t>(cfg.bot_count);
        hdr.game_duration = static_cast<uint16_t>(cfg.game_duration);
        ASSERT_TRUE(writer.open(path, hdr));

        GameSim sim(cfg, &writer);
        ASSERT_TRUE(sim.apply_join(0, 10, "Alice", 5, PROTOCOL_VERSION).accepted);
        ASSERT_TRUE(sim.apply_join(1, 20, "Bob", 3, PROTOCOL_VERSION).accepted);

        uint32_t seq_a = 1, seq_b = 1;
        for (int t = 0; t < 80; ++t) {
            if (t % 10 == 0) {
                (void)sim.apply_move(0, 10, static_cast<Dir>(t % 4), seq_a++, t * 100);
            }
            if (t % 12 == 0) {
                (void)sim.apply_move(1, 20, static_cast<Dir>((t + 1) % 4), seq_b++, t * 100);
            }
            if (t == 50) {
                ASSERT_TRUE(sim.apply_disconnect(1, 20));
            }
            sim.step_tick();
        }
        expected_final_hash = sim.state_hash();
    }

    // Replay into a fresh GameSim and assert every single record hash matches
    maze::core::EventJournalReader reader;
    maze::core::JournalHeader hdr{};
    ASSERT_TRUE(reader.open(path, hdr));

    GameSim replay(SimConfig{hdr.maze_size, hdr.tick_rate, hdr.game_duration,
                             hdr.maze_seed, hdr.bot_count});
    std::array<uint32_t, maze::proto::MAX_PLAYERS> sessions{};
    maze::core::JournalRecord rec{};
    std::string name;
    std::size_t count = 0;

    while (reader.read_next(rec, name)) {
        switch (static_cast<maze::core::JournalEventKind>(rec.kind)) {
            case maze::core::JournalEventKind::Join:
                sessions[rec.slot] = rec.seq;
                (void)replay.apply_join(rec.slot, rec.seq, name.data(), name.size(), PROTOCOL_VERSION);
                break;
            case maze::core::JournalEventKind::Move:
                (void)replay.apply_move(rec.slot, sessions[rec.slot],
                                        static_cast<Dir>(rec.aux), rec.seq, 0, true);
                break;
            case maze::core::JournalEventKind::Disconnect:
                (void)replay.apply_disconnect(rec.slot, rec.seq);
                sessions[rec.slot] = 0;
                break;
            case maze::core::JournalEventKind::TickEnd:
                replay.step_tick();
                break;
        }
        EXPECT_EQ(replay.state_hash(), rec.state_hash) << "Divergence at record " << count;
        ++count;
    }

    EXPECT_GT(count, 80u);
    EXPECT_EQ(replay.state_hash(), expected_final_hash);
    reader.close();
    std::remove(path.c_str());
}
