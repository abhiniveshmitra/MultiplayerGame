#include "server/game_server.h"
#include "core/cli_parse.h"
#include "core/clock.h"
#include "core/console.h"

#include <atomic>
#include <csignal>
#include <exception>
#include <iomanip>
#include <iostream>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

namespace {

std::atomic<maze::server::GameServer*> g_server{nullptr};

void handle_signal(int) {
    if (auto* srv = g_server.load(std::memory_order_acquire)) {
        srv->request_stop();
    }
}

void pin_to_core(int core_id) {
#ifdef _WIN32
    const DWORD_PTR mask = 1ULL << core_id;
    if (SetThreadAffinityMask(GetCurrentThread(), mask) != 0) {
        std::cout << "[SYS] Pinned game thread to core " << core_id << '\n';
    }
#elif defined(__linux__)
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(core_id, &cpuset);
    if (pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset) == 0) {
        std::cout << "[SYS] Pinned game thread to core " << core_id << '\n';
    }
#else
    (void)core_id;
    std::cout << "[SYS] Core pinning not supported on this platform\n";
#endif
}

void print_usage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "Options:\n"
              << "  --port <port>        UDP port, 0..65535 (default: 8080; 0=ephemeral)\n"
              << "  --tick-rate <hz>     Tick rate in Hz, 10..240 (default: 64)\n"
              << "  --maze-size <n>      Maze size, odd 9..41 (default: 21)\n"
              << "  --duration <secs>    Match duration, 1..3600s (default: 120)\n"
              << "  --seed <n>           Deterministic maze seed (default: random)\n"
              << "  --bots <n>           Spawn BFS AI bots, 0..31 (default: 0)\n"
              << "  --core <n>           Pin game loop thread to CPU core\n"
              << "  --buf-kb <kb>        UDP SO_RCVBUF/SO_SNDBUF KB (default: 1024)\n"
              << "  --record <file>      Record deterministic binary event journal\n"
              << "  --busy-poll          Dedicated spin-wait on net & game threads\n"
              << "  --help               Show this help\n";
}

} // namespace

int main(int argc, char* argv[]) {
    maze::core::setup_console();
    const auto& cal = maze::core::HighResClock::calibrate();

    maze::server::GameConfig config;
    int pin_core = -1;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            if (!maze::core::parse_u16_range(argv[++i], 0, 65535, config.port)) {
                std::cerr << "[ARGS] Invalid --port (expected 0..65535)\n";
                return 1;
            }
        } else if (arg == "--tick-rate" && i + 1 < argc) {
            if (!maze::core::parse_int_range(argv[++i], 10, 240, config.tick_rate)) {
                std::cerr << "[ARGS] Invalid --tick-rate (expected 10..240)\n";
                return 1;
            }
        } else if (arg == "--maze-size" && i + 1 < argc) {
            if (!maze::core::parse_int_range(argv[++i], 9, 41, config.maze_size)) {
                std::cerr << "[ARGS] Invalid --maze-size (expected 9..41)\n";
                return 1;
            }
        } else if (arg == "--duration" && i + 1 < argc) {
            if (!maze::core::parse_int_range(argv[++i], 1, 3600, config.game_duration)) {
                std::cerr << "[ARGS] Invalid --duration (expected 1..3600)\n";
                return 1;
            }
        } else if (arg == "--seed" && i + 1 < argc) {
            if (!maze::core::parse_u32_range(argv[++i], 0, UINT32_MAX, config.maze_seed)) {
                std::cerr << "[ARGS] Invalid --seed (expected uint32)\n";
                return 1;
            }
        } else if (arg == "--bots" && i + 1 < argc) {
            if (!maze::core::parse_int_range(argv[++i], 0, 31, config.bot_count)) {
                std::cerr << "[ARGS] Invalid --bots (expected 0..31)\n";
                return 1;
            }
        } else if (arg == "--core" && i + 1 < argc) {
            if (!maze::core::parse_int_range(argv[++i], 0, 63, pin_core)) {
                std::cerr << "[ARGS] Invalid --core (expected 0..63)\n";
                return 1;
            }
        } else if (arg == "--buf-kb" && i + 1 < argc) {
            if (!maze::core::parse_int_range(argv[++i], 64, 16384, config.socket_buf_kb)) {
                std::cerr << "[ARGS] Invalid --buf-kb (expected 64..16384)\n";
                return 1;
            }
        } else if (arg == "--record" && i + 1 < argc) {
            config.record_path = argv[++i];
        } else if (arg == "--busy-poll") {
            config.busy_poll = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        } else {
            std::cerr << "[ARGS] Unknown or incomplete argument: " << arg << '\n';
            print_usage(argv[0]);
            return 1;
        }
    }

    std::cout << "\n  +------------------------------------------------+\n"
              << "  |   HFT Maze Server v3.0 (Hardened Lock-Free)    |\n"
              << "  +------------------------------------------------+\n"
              << "  | Port:      " << config.port << " (UDP, max 32 players)\n"
              << "  | Tick Rate: " << config.tick_rate << " Hz"
              << (config.busy_poll ? " [busy-poll]" : " [adaptive-poll]") << '\n'
              << "  | Maze:      " << config.maze_size << "x" << config.maze_size << '\n'
              << "  | Duration:  " << config.game_duration << "s | Bots: " << config.bot_count << '\n'
              << "  | Clock:     " << (cal.use_tsc ? "TSC" : "steady_clock");
    if (cal.use_tsc) {
        std::cout << " @ " << std::fixed << std::setprecision(2)
                  << (static_cast<double>(cal.freq_hz) / 1.0e9) << " GHz";
    }
    std::cout << "\n  +------------------------------------------------+\n\n";

    if (pin_core >= 0) {
        pin_to_core(pin_core);
    }

    try {
        maze::server::GameServer server(config);
        g_server.store(&server, std::memory_order_release);
        std::signal(SIGINT, handle_signal);
        std::signal(SIGTERM, handle_signal);
        server.run();
        g_server.store(nullptr, std::memory_order_release);
    } catch (const std::exception& e) {
        g_server.store(nullptr, std::memory_order_release);
        std::cerr << "[FATAL] " << e.what() << '\n';
        return 1;
    }

    return 0;
}
