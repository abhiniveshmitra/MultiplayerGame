#include "client/game_client.h"
#include "core/cli_parse.h"
#include "core/clock.h"
#include "core/console.h"

#include <exception>
#include <iomanip>
#include <iostream>
#include <string>

namespace {

void print_usage(const char* prog) {
    std::cout << "Usage: " << prog << " <server_ip> [options]\n"
              << "Options:\n"
              << "  --port <port>    Server UDP port, 1..65535 (default: 8080)\n"
              << "  --name <name>    Player name (default: Player)\n"
              << "  --help           Show this help\n";
}

} // namespace

int main(int argc, char* argv[]) {
    maze::core::setup_console();
    const auto& cal = maze::core::HighResClock::calibrate();

    maze::client::ClientConfig config;

    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    const std::string first_arg = argv[1];
    if (first_arg == "--help" || first_arg == "-h") {
        print_usage(argv[0]);
        return 0;
    }

    config.server_ip = first_arg;

    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            if (!maze::core::parse_u16_range(argv[++i], 1, 65535, config.port)) {
                std::cerr << "[ARGS] Invalid --port (expected 1..65535)\n";
                return 1;
            }
        } else if (arg == "--name" && i + 1 < argc) {
            config.player_name = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        } else {
            std::cerr << "[ARGS] Unknown or incomplete argument: " << arg << '\n';
            print_usage(argv[0]);
            return 1;
        }
    }

    std::cout << "HFT Maze Client v3.0 -> " << config.server_ip << ':' << config.port
              << " as '" << config.player_name << "' (clock: "
              << (cal.use_tsc ? "TSC" : "steady_clock");
    if (cal.use_tsc) {
        std::cout << " @ " << std::fixed << std::setprecision(2)
                  << (static_cast<double>(cal.freq_hz) / 1.0e9) << " GHz";
    }
    std::cout << ")\n";

    try {
        maze::client::GameClient client(config);
        client.run();
    } catch (const std::exception& e) {
        std::cerr << "[FATAL] " << e.what() << '\n';
        return 1;
    }

    return 0;
}
