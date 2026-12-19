#include "server/game_server.h"
#include "core/console.h"
#include <iostream>
#include <string>
#include <cstring>
#include <exception>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sched.h>
#include <pthread.h>
#endif

void pin_to_core(int core_id) {
#ifdef _WIN32
    DWORD_PTR mask = 1ULL << core_id;
    SetThreadAffinityMask(GetCurrentThread(), mask);
    std::cout << "[SYS] Pinned game thread to core " << core_id << std::endl;
#elif defined(__linux__)
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(core_id, &cpuset);
    if (pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset) == 0) {
        std::cout << "[SYS] Pinned game thread to core " << core_id << std::endl;
    }
#else
    (void)core_id;
    std::cout << "[SYS] Core pinning not supported on this platform" << std::endl;
#endif
}

void print_usage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "Options:\n"
              << "  --port <port>        Server port (default: 8080)\n"
              << "  --tick-rate <hz>     Tick rate in Hz (default: 64)\n"
              << "  --maze-size <n>      Maze dimensions (default: 21, must be odd)\n"
              << "  --duration <secs>    Game duration in seconds (default: 120)\n"
              << "  --seed <n>           Maze seed (default: random)\n"
              << "  --core <n>           CPU core to pin game thread to\n"
              << "  --help               Show this help\n";
}

int main(int argc, char* argv[]) {
    maze::core::setup_console();

    maze::server::GameConfig config;
    int pin_core = -1;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            config.port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--tick-rate" && i + 1 < argc) {
            config.tick_rate = std::stoi(argv[++i]);
        } else if (arg == "--maze-size" && i + 1 < argc) {
            config.maze_size = std::stoi(argv[++i]);
        } else if (arg == "--duration" && i + 1 < argc) {
            config.game_duration = std::stoi(argv[++i]);
        } else if (arg == "--seed" && i + 1 < argc) {
            config.maze_seed = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (arg == "--core" && i + 1 < argc) {
            pin_core = std::stoi(argv[++i]);
        } else if (arg == "--help") {
            print_usage(argv[0]);
            return 0;
        }
    }

    auto pad = [](const std::string& label, const std::string& value, int width = 42) {
        std::string line = "  " + label + value;
        int pad_len = width - 2 - static_cast<int>(line.size());
        if (pad_len < 0) pad_len = 0;
        return line + std::string(pad_len, ' ');
    };

    std::string maze_str = std::to_string(config.maze_size) + "x" + std::to_string(config.maze_size);

    std::cout << "\n"
              << "  +------------------------------------------+\n"
              << "  |   HFT-Grade Maze Game Server v1.0.0      |\n"
              << "  +------------------------------------------+\n"
              << "  |" << pad("Port:      ", std::to_string(config.port))       << "|\n"
              << "  |" << pad("Tick Rate: ", std::to_string(config.tick_rate) + " Hz") << "|\n"
              << "  |" << pad("Maze:      ", maze_str)                           << "|\n"
              << "  |" << pad("Duration:  ", std::to_string(config.game_duration) + "s") << "|\n"
              << "  +------------------------------------------+\n\n";

    // Pin game thread to specified core
    if (pin_core >= 0) {
        pin_to_core(pin_core);
    }

    try {
        maze::server::GameServer server(config);
        server.run();
    } catch (const std::exception& e) {
        std::cerr << "[FATAL] " << e.what() << std::endl;
        return 1;
    }

    return 0;
}
