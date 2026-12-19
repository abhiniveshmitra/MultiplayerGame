// ============================================================================
// load_gen — Headless Multi-Client UDP Load Generator & RTT Profiler
// ============================================================================
// Spawns N real ENet clients connected to a running maze_server, blasts Move
// packets at the target rate, and measures TRUE end-to-end wire-level RTT
// using HDRHistogram (never evicts tail outliers).
// ============================================================================

#include "core/cli_parse.h"
#include "core/clock.h"
#include "core/console.h"
#include "core/cpu_hint.h"
#include "core/hdr_histogram.h"
#include "core/protocol.h"
#include "net/enet_alloc.h"
#include "net/net_client.h"

#include <chrono>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

struct BotConn {
    std::unique_ptr<maze::net::NetClient> net;
    uint16_t player_id = 0;
    uint32_t seq = 0;
    uint32_t last_ack = 0;
    uint32_t snap_seq = 0;
    bool welcomed = false;
};

int main(int argc, char* argv[]) {
    maze::core::setup_console();
    const auto& cal = maze::core::HighResClock::calibrate();

    std::string host = "127.0.0.1";
    uint16_t port = 8080;
    int num_clients = 16;
    int duration_secs = 5;
    int move_rate_hz = 15;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            if (!maze::core::parse_u16_range(argv[++i], 1, 65535, port)) return 1;
        } else if (arg == "--clients" && i + 1 < argc) {
            if (!maze::core::parse_int_range(argv[++i], 1, 32, num_clients)) return 1;
        } else if (arg == "--duration" && i + 1 < argc) {
            if (!maze::core::parse_int_range(argv[++i], 1, 300, duration_secs)) return 1;
        } else if (arg == "--rate" && i + 1 < argc) {
            if (!maze::core::parse_int_range(argv[++i], 1, 60, move_rate_hz)) return 1;
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: " << argv[0]
                      << " [--host IP] [--port P] [--clients 1..32] [--duration S] [--rate HZ]\n";
            return 0;
        }
    }

    std::cout << "load_gen -> " << host << ':' << port
              << " | clients=" << num_clients
              << " | duration=" << duration_secs << "s"
              << " | rate=" << move_rate_hz << " moves/s/client"
              << " | clock=" << (cal.use_tsc ? "TSC" : "steady_clock") << '\n';

    std::vector<BotConn> bots;
    bots.reserve(static_cast<std::size_t>(num_clients));

    uint8_t buf[64]{};
    for (int i = 0; i < num_clients; ++i) {
        BotConn bc;
        bc.net = std::make_unique<maze::net::NetClient>(128);
        if (!bc.net->connect(host, port, 3000)) {
            std::cerr << "[LOAD] Client " << i << " failed to connect\n";
            continue;
        }
        bc.net->start();
        maze::proto::JoinMsg join;
        join.set_name("Load" + std::to_string(i));
        const auto len = maze::proto::serialize(
            buf, maze::proto::MsgType::Join, join, maze::proto::PROTOCOL_VERSION);
        (void)bc.net->send(buf, len, true);
        bots.push_back(std::move(bc));
    }

    if (bots.empty()) {
        std::cerr << "[LOAD] No clients connected.\n";
        return 1;
    }

    maze::core::HDRHistogram rtt_us_hist;
    uint64_t moves_sent = 0;
    uint64_t snaps_recv = 0;
    const uint64_t move_interval_us = 1'000'000ULL / static_cast<uint64_t>(move_rate_hz);
    uint64_t next_send_us = maze::core::HighResClock::now_us();
    const auto end_time = std::chrono::steady_clock::now() + std::chrono::seconds(duration_secs);
    maze::net::ControlEvent ctrl{};
    maze::net::ClientSnapshot snap{};

    while (std::chrono::steady_clock::now() < end_time) {
        const uint64_t now_us = maze::core::HighResClock::now_us();

        for (std::size_t i = 0; i < bots.size(); ++i) {
            auto& b = bots[i];
            while (b.net->poll_control(ctrl)) {
                if (ctrl.kind == maze::net::ControlEvent::Kind::Welcome) {
                    const auto* w = maze::proto::parse_payload_strict<maze::proto::WelcomeMsg>(
                        ctrl.data, ctrl.len);
                    if (w) {
                        b.player_id = w->player_id;
                        b.welcomed = true;
                    }
                }
            }
            if (b.net->load_latest_snapshot(b.snap_seq, snap)) {
                ++snaps_recv;
                if (b.welcomed) {
                    for (int p = 0; p < snap.header.player_count; ++p) {
                        const auto& ps = snap.players[p];
                        if (ps.id == b.player_id && ps.last_ack_seq > b.last_ack &&
                            ps.last_client_ts_us > 0 && now_us >= ps.last_client_ts_us) {
                            b.last_ack = ps.last_ack_seq;
                            rtt_us_hist.record(now_us - ps.last_client_ts_us);
                        }
                    }
                }
            }
        }

        if (now_us >= next_send_us) {
            next_send_us += move_interval_us;
            for (std::size_t i = 0; i < bots.size(); ++i) {
                auto& b = bots[i];
                if (!b.welcomed) continue;
                maze::proto::MoveMsg mv;
                mv.player_id = b.player_id;
                mv.direction = static_cast<maze::proto::Dir>((b.seq + i) % 4);
                mv.sequence = ++b.seq;
                mv.client_ts_us = maze::core::HighResClock::now_us();
                const auto len = maze::proto::serialize(buf, maze::proto::MsgType::Move, mv);
                if (b.net->send(buf, len, false)) ++moves_sent;
            }
        }

        maze::core::cpu_pause();
    }

    for (auto& b : bots) b.net->stop();

    const auto rtt = rtt_us_hist.summarize();
    const auto alloc = maze::net::enet_slab_stats();
    const double hit_pct = alloc.total_allocs > 0
        ? (100.0 * static_cast<double>(alloc.slab_hits) / static_cast<double>(alloc.total_allocs))
        : 100.0;

    std::cout << "\n  +----------------------------------------------+\n"
              << "  |      End-to-End UDP Load Test Results        |\n"
              << "  +----------------------------------------------+\n"
              << "  |  Connected:  " << bots.size() << " clients\n"
              << "  |  Moves sent: " << moves_sent << " | Snaps recv: " << snaps_recv << '\n'
              << "  |  RTT samples:" << rtt.count << '\n'
              << "  |  RTT min:    " << (rtt.min / 1000.0) << " ms (" << rtt.min << " us)\n"
              << "  |  RTT mean:   " << std::fixed << std::setprecision(2) << (rtt.mean / 1000.0) << " ms\n"
              << "  |  RTT p50:    " << (rtt.p50 / 1000.0) << " ms (" << rtt.p50 << " us)\n"
              << "  |  RTT p95:    " << (rtt.p95 / 1000.0) << " ms (" << rtt.p95 << " us)\n"
              << "  |  RTT p99:    " << (rtt.p99 / 1000.0) << " ms (" << rtt.p99 << " us)\n"
              << "  |  RTT p99.9:  " << (rtt.p999 / 1000.0) << " ms (" << rtt.p999 << " us)\n"
              << "  |  RTT max:    " << (rtt.max / 1000.0) << " ms (" << rtt.max << " us)\n"
              << "  |  ENet slab:  " << std::setprecision(1) << hit_pct << "% hit ("
              << alloc.slab_hits << "/" << alloc.total_allocs << ")\n"
              << "  +----------------------------------------------+\n";
    return 0;
}
