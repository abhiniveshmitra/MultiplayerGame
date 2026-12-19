#include "client/game_client.h"
#include "core/console.h"
#include <iostream>
#include <string>
#include <exception>

void print_usage(const char* prog) {
    std::cout << "Usage: " << prog << " <server_ip> [options]\n"
              << "Options:\n"
              << "  --port <port>    Server port (default: 8080)\n"
              << "  --name <name>    Player name (default: Player)\n"
              << "  --help           Show this help\n";
}

int main(int argc, char* argv[]) {
    maze::core::setup_console();

    maze::client::ClientConfig config;

    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    std::string first_arg = argv[1];
    if (first_arg == "--help" || first_arg == "-h") {
        print_usage(argv[0]);
        return 0;
    }

    config.server_ip = first_arg;

    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            config.port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--name" && i + 1 < argc) {
            config.player_name = argv[++i];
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

    std::string server_str = config.server_ip + ":" + std::to_string(config.port);

    std::cout << "\n"
              << "  +------------------------------------------+\n"
              << "  |   HFT-Grade Maze Game Client v1.0.0      |\n"
              << "  +------------------------------------------+\n"
              << "  |" << pad("Server: ", server_str)           << "|\n"
              << "  |" << pad("Name:   ", config.player_name)   << "|\n"
              << "  +------------------------------------------+\n\n";

    try {
        maze::client::GameClient client(config);
        client.run();
    } catch (const std::exception& e) {
        std::cerr << "[FATAL] " << e.what() << std::endl;
        return 1;
    }

    return 0;
}
