#include <gtest/gtest.h>
#include "core/protocol.h"
#include <cstring>
#include <string>

using namespace maze::proto;

TEST(Protocol, StructSizesAndMTUBudget) {
    EXPECT_EQ(sizeof(MsgHeader), 4u);
    EXPECT_EQ(sizeof(JoinMsg), 32u);
    EXPECT_EQ(sizeof(WelcomeMsg), 16u);
    EXPECT_EQ(sizeof(MoveMsg), 16u);
    EXPECT_EQ(sizeof(TreasureState), 6u);
    EXPECT_EQ(sizeof(PlayerState), 36u);
    EXPECT_EQ(sizeof(StateSnapHeader), 36u);
    EXPECT_EQ(sizeof(GameOverMsg), 20u);
    EXPECT_EQ(sizeof(KickMsg), 64u);

    constexpr std::size_t max_snap_bytes =
        sizeof(MsgHeader) + sizeof(StateSnapHeader) + MAX_PLAYERS * sizeof(PlayerState);
    EXPECT_LE(max_snap_bytes, 1200u);
}

TEST(Protocol, JoinMsgRoundTrip) {
    JoinMsg join;
    join.set_name("TestPlayer");

    uint8_t buffer[256]{};
    const auto len = serialize(buffer, MsgType::Join, join, PROTOCOL_VERSION);
    EXPECT_EQ(len, sizeof(MsgHeader) + sizeof(JoinMsg));

    const auto* header = parse_header(buffer, len);
    ASSERT_NE(header, nullptr);
    EXPECT_EQ(header->type, MsgType::Join);
    EXPECT_EQ(header->flags, PROTOCOL_VERSION);
    EXPECT_EQ(static_cast<uint16_t>(header->payload_len), sizeof(JoinMsg));

    JoinMsg parsed{};
    ASSERT_TRUE(read_payload_exact(buffer, len, parsed));
    EXPECT_STREQ(parsed.username, "TestPlayer");
}

TEST(Protocol, MoveMsgRoundTrip) {
    MoveMsg move;
    move.player_id = 42;
    move.direction = Dir::Up;
    move.sequence = 12345;
    move.client_ts_us = 9876543210ULL;

    uint8_t buffer[256]{};
    const auto len = serialize(buffer, MsgType::Move, move);
    EXPECT_EQ(len, sizeof(MsgHeader) + sizeof(MoveMsg));

    MoveMsg parsed{};
    ASSERT_TRUE(read_payload_exact(buffer, len, parsed));
    EXPECT_EQ(static_cast<uint16_t>(parsed.player_id), 42u);
    EXPECT_EQ(parsed.direction, Dir::Up);
    EXPECT_EQ(static_cast<uint32_t>(parsed.sequence), 12345u);
    EXPECT_EQ(static_cast<uint64_t>(parsed.client_ts_us), 9876543210ULL);
}

TEST(Protocol, JoinMsgLongNameTruncated) {
    JoinMsg join;
    std::string long_name(100, 'X');
    join.set_name(long_name);
    EXPECT_EQ(std::strlen(join.username), JoinMsg::MAX_NAME);
}

TEST(Protocol, ParseTooSmall) {
    uint8_t small_hdr[2] = {0, 0};
    EXPECT_EQ(parse_header(small_hdr, sizeof(small_hdr)), nullptr);
    EXPECT_EQ(parse_header(nullptr, 10), nullptr);

    uint8_t hdr_only[sizeof(MsgHeader)]{};
    EXPECT_EQ(parse_payload<MoveMsg>(hdr_only, sizeof(hdr_only)), nullptr);
}

TEST(Protocol, StateSnapV2WithTreasuresAndAckEcho) {
    StateSnapHeader snap{};
    snap.tick = 100;
    snap.server_ts_us = 1234567890ULL;
    snap.server_tick_proc_us = 14;
    snap.player_count = 2;
    snap.time_remaining_secs = 60;
    snap.treasures[0] = {5, 7, 3, static_cast<uint8_t>(TreasureKind::Gold)};
    snap.treasures[1] = {9, 11, 1, static_cast<uint8_t>(TreasureKind::Gem)};
    snap.treasures[2] = {3, 13, 1, static_cast<uint8_t>(TreasureKind::Gem)};

    PlayerState players[2]{};
    players[0].id = 1;
    players[0].x = 3;
    players[0].y = 4;
    players[0].score = 6;
    players[0].last_ack_seq = 77;
    players[0].last_client_ts_us = 444444ULL;
    std::memcpy(players[0].name, "Alice", 6);

    players[1].id = 2;
    players[1].x = 6;
    players[1].y = 8;
    players[1].score = 2;
    players[1].last_ack_seq = 33;
    players[1].last_client_ts_us = 555555ULL;
    std::memcpy(players[1].name, "Bob", 4);

    uint8_t buffer[1200]{};
    const auto len = serialize_with_tail(buffer, MsgType::StateSnap,
                                         &snap, sizeof(snap),
                                         players, sizeof(players));
    EXPECT_EQ(len, sizeof(MsgHeader) + sizeof(StateSnapHeader) + sizeof(players));

    StateSnapHeader parsed_snap{};
    ASSERT_TRUE(read_payload_strict(buffer, len, parsed_snap));
    EXPECT_EQ(static_cast<uint32_t>(parsed_snap.tick), 100u);
    EXPECT_EQ(static_cast<uint16_t>(parsed_snap.server_tick_proc_us), 14u);
    EXPECT_EQ(static_cast<uint16_t>(parsed_snap.player_count), 2u);
    EXPECT_EQ(static_cast<uint8_t>(parsed_snap.treasures[0].value), 3u);
    EXPECT_EQ(static_cast<uint8_t>(parsed_snap.treasures[1].value), 1u);

    PlayerState p0{};
    std::memcpy(&p0, buffer + sizeof(MsgHeader) + sizeof(StateSnapHeader), sizeof(p0));
    EXPECT_EQ(static_cast<uint16_t>(p0.id), 1u);
    EXPECT_EQ(static_cast<uint32_t>(p0.last_ack_seq), 77u);
    EXPECT_EQ(static_cast<uint64_t>(p0.last_client_ts_us), 444444ULL);
    EXPECT_STREQ(p0.name, "Alice");
}

TEST(Protocol, AllDirections) {
    EXPECT_EQ(static_cast<uint8_t>(Dir::Up), 0u);
    EXPECT_EQ(static_cast<uint8_t>(Dir::Down), 1u);
    EXPECT_EQ(static_cast<uint8_t>(Dir::Left), 2u);
    EXPECT_EQ(static_cast<uint8_t>(Dir::Right), 3u);
}
