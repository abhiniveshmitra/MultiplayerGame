#include <gtest/gtest.h>
#include "core/protocol.h"
#include <cstring>

using namespace maze::proto;

TEST(Protocol, MsgHeaderSize) {
    EXPECT_EQ(sizeof(MsgHeader), 4u);
}

TEST(Protocol, JoinMsgRoundTrip) {
    JoinMsg join;
    join.set_name("TestPlayer");

    uint8_t buffer[256];
    auto len = serialize(buffer, MsgType::Join, join);

    EXPECT_EQ(len, sizeof(MsgHeader) + sizeof(JoinMsg));

    const auto* header = parse_header(buffer, len);
    ASSERT_NE(header, nullptr);
    EXPECT_EQ(header->type, MsgType::Join);
    EXPECT_EQ(header->payload_len, sizeof(JoinMsg));

    const auto* parsed = parse_payload<JoinMsg>(buffer, len);
    ASSERT_NE(parsed, nullptr);
    EXPECT_STREQ(parsed->username, "TestPlayer");
}

TEST(Protocol, MoveMsgRoundTrip) {
    MoveMsg move;
    move.player_id = 42;
    move.direction = Dir::Up;
    move.sequence = 12345;
    move.client_ts_us = 9876543210ULL;

    uint8_t buffer[256];
    auto len = serialize(buffer, MsgType::Move, move);

    EXPECT_EQ(len, sizeof(MsgHeader) + sizeof(MoveMsg));
    EXPECT_EQ(sizeof(MoveMsg), 16u);

    const auto* parsed = parse_payload<MoveMsg>(buffer, len);
    ASSERT_NE(parsed, nullptr);
    EXPECT_EQ(parsed->player_id, 42);
    EXPECT_EQ(parsed->direction, Dir::Up);
    EXPECT_EQ(parsed->sequence, 12345u);
    EXPECT_EQ(parsed->client_ts_us, 9876543210ULL);
}

TEST(Protocol, JoinMsgLongName) {
    JoinMsg join;
    std::string long_name(100, 'X');  // Longer than MAX_NAME
    join.set_name(long_name);

    EXPECT_EQ(std::strlen(join.username), JoinMsg::MAX_NAME);
}

TEST(Protocol, ParseHeader_TooSmall) {
    uint8_t buffer[2] = {0, 0};
    const auto* header = parse_header(buffer, 2);
    EXPECT_EQ(header, nullptr);
}

TEST(Protocol, ParsePayload_TooSmall) {
    uint8_t buffer[sizeof(MsgHeader)] = {};
    const auto* parsed = parse_payload<MoveMsg>(buffer, sizeof(MsgHeader));
    EXPECT_EQ(parsed, nullptr);
}

TEST(Protocol, StateSnapHeaderWithPlayers) {
    StateSnapHeader snap;
    snap.tick = 100;
    snap.server_ts_us = 1234567890;
    snap.player_count = 2;
    snap.treasure_x = 5;
    snap.treasure_y = 7;
    snap.time_remaining_secs = 60;

    PlayerState players[2];
    players[0] = {1, 3, 4, 2, "Alice"};
    players[1] = {2, 6, 8, 5, "Bob"};

    uint8_t buffer[1024];
    auto len = serialize_with_tail(buffer, MsgType::StateSnap,
                                    &snap, sizeof(snap),
                                    players, 2 * sizeof(PlayerState));

    EXPECT_EQ(len, sizeof(MsgHeader) + sizeof(StateSnapHeader) + 2 * sizeof(PlayerState));

    const auto* parsed_header = parse_header(buffer, len);
    ASSERT_NE(parsed_header, nullptr);
    EXPECT_EQ(parsed_header->type, MsgType::StateSnap);

    const auto* parsed_snap = parse_payload<StateSnapHeader>(buffer, len);
    ASSERT_NE(parsed_snap, nullptr);
    EXPECT_EQ(parsed_snap->tick, 100u);
    EXPECT_EQ(parsed_snap->player_count, 2);

    // Parse player data
    const auto* p0 = reinterpret_cast<const PlayerState*>(
        buffer + sizeof(MsgHeader) + sizeof(StateSnapHeader));
    EXPECT_EQ(p0->id, 1);
    EXPECT_EQ(p0->x, 3);
    EXPECT_EQ(p0->score, 2);
}

TEST(Protocol, AllDirections) {
    EXPECT_EQ(static_cast<uint8_t>(Dir::Up), 0);
    EXPECT_EQ(static_cast<uint8_t>(Dir::Down), 1);
    EXPECT_EQ(static_cast<uint8_t>(Dir::Left), 2);
    EXPECT_EQ(static_cast<uint8_t>(Dir::Right), 3);
}
