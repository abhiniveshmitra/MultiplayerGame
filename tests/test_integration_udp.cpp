#include <gtest/gtest.h>
#include "core/clock.h"
#include "core/protocol.h"
#include "net/net_client.h"
#include "server/game_server.h"

#include <chrono>
#include <cstring>
#include <thread>

using namespace maze;

TEST(IntegrationUDP, JoinMoveAckEchoAndVersionKick) {
    server::GameConfig cfg;
    cfg.port = 0;  // Ephemeral port — zero CI port collisions
    cfg.maze_size = 15;
    cfg.tick_rate = 64;
    cfg.game_duration = 10;
    cfg.maze_seed = 2026;
    cfg.bot_count = 1;

    server::GameServer srv(cfg);
    srv.start_async();
    const uint16_t port = srv.bound_port();
    ASSERT_GT(port, 0u);

    // 1. Wrong protocol version client must be kicked
    {
        net::NetClient bad_client;
        ASSERT_TRUE(bad_client.connect("127.0.0.1", port, 3000));
        bad_client.start();

        proto::JoinMsg join;
        join.set_name("BadClient");
        uint8_t buf[64]{};
        const auto len = proto::serialize(buf, proto::MsgType::Join, join, proto::PROTOCOL_VERSION + 1);
        ASSERT_TRUE(bad_client.send(buf, len, true));

        bool got_kick = false;
        net::ControlEvent evt{};
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline && !got_kick) {
            if (bad_client.poll_control(evt) && evt.kind == net::ControlEvent::Kind::Kick) {
                got_kick = true;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        EXPECT_TRUE(got_kick);
        bad_client.stop();
    }

    // 2. Valid client joins, receives Welcome + maze + StateSnap with echoed ack & RTT timestamp
    {
        net::NetClient client;
        ASSERT_TRUE(client.connect("127.0.0.1", port, 3000));
        client.start();

        proto::JoinMsg join;
        join.set_name("Alice");
        uint8_t buf[64]{};
        auto len = proto::serialize(buf, proto::MsgType::Join, join, proto::PROTOCOL_VERSION);
        ASSERT_TRUE(client.send(buf, len, true));

        uint16_t my_id = 0;
        bool got_welcome = false;
        net::ControlEvent evt{};
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline && !got_welcome) {
            if (client.poll_control(evt) && evt.kind == net::ControlEvent::Kind::Welcome) {
                proto::WelcomeMsg w{};
                ASSERT_TRUE(proto::read_payload_strict(evt.data, evt.len, w));
                EXPECT_EQ(static_cast<uint16_t>(w.maze_width), 15u);
                EXPECT_EQ(static_cast<uint8_t>(w.protocol_version), proto::PROTOCOL_VERSION);
                my_id = w.player_id;
                got_welcome = true;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        ASSERT_TRUE(got_welcome);
        ASSERT_GT(my_id, 0u);

        // Send a move with sequence 7 and timestamp
        const uint64_t sent_ts = core::HighResClock::now_us();
        proto::MoveMsg move;
        move.player_id = my_id;
        move.direction = proto::Dir::Right;
        move.sequence = 7;
        move.client_ts_us = sent_ts;
        len = proto::serialize(buf, proto::MsgType::Move, move);
        ASSERT_TRUE(client.send(buf, len, false));

        bool got_ack = false;
        uint32_t last_seq = 0;
        net::ClientSnapshot snap{};
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline && !got_ack) {
            if (client.load_latest_snapshot(last_seq, snap)) {
                EXPECT_EQ(static_cast<uint16_t>(snap.header.player_count), 2u);  // Alice + 1 bot
                for (int i = 0; i < snap.header.player_count; ++i) {
                    proto::PlayerState ps{};
                    std::memcpy(&ps, &snap.players[i], sizeof(ps));
                    if (ps.id == my_id && ps.last_ack_seq == 7u) {
                        EXPECT_EQ(static_cast<uint64_t>(ps.last_client_ts_us), sent_ts);
                        EXPECT_STREQ(ps.name, "Alice");
                        got_ack = true;
                    }
                }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        EXPECT_TRUE(got_ack);
        client.stop();
    }

    srv.stop();
}
