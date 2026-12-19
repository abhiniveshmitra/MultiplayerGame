// ============================================================================
// libFuzzer Harness — Wire Protocol Parser, Sanitizer & GameSim Ingestion
// ============================================================================
// Build with Clang:
//   cmake -B build-fuzz -DCMAKE_CXX_COMPILER=clang++ -DMAZE_ENABLE_FUZZ=ON
//   cmake --build build-fuzz --target fuzz_protocol
//   ./build-fuzz/fuzz_protocol -max_total_time=60
// ============================================================================

#include "core/protocol.h"
#include "server/game_sim.h"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, std::size_t size) {
    // 1. Fuzz header & payload parsers
    (void)maze::proto::parse_header(data, size);
    (void)maze::proto::parse_payload_exact<maze::proto::JoinMsg>(data, size);
    (void)maze::proto::parse_payload_exact<maze::proto::MoveMsg>(data, size);
    (void)maze::proto::parse_payload_strict<maze::proto::StateSnapHeader>(data, size);
    (void)maze::proto::parse_payload_exact<maze::proto::GameOverMsg>(data, size);
    (void)maze::proto::parse_payload_exact<maze::proto::KickMsg>(data, size);

    // 2. Fuzz username sanitizer
    char sanitized[16]{};
    (void)maze::proto::sanitize_username(
        sanitized, sizeof(sanitized), reinterpret_cast<const char*>(data), size);

    // 3. Fuzz GameSim state transitions with deterministic seed
    static maze::server::GameSim sim(maze::server::SimConfig{15, 64, 60, 42, 1});
    if (size >= 4) {
        const uint16_t slot = static_cast<uint16_t>(data[0] % maze::proto::MAX_PLAYERS);
        const uint32_t session = 1U + data[1];
        const uint8_t op = data[2] % 4;
        switch (op) {
            case 0:
                (void)sim.apply_join(slot, session, reinterpret_cast<const char*>(data),
                                     size > 32 ? 32 : size, data[3]);
                break;
            case 1:
                (void)sim.apply_move(slot, session, static_cast<maze::proto::Dir>(data[3]),
                                     static_cast<uint32_t>(size), 1234ULL);
                break;
            case 2:
                (void)sim.apply_disconnect(slot, session);
                break;
            default:
                sim.step_tick();
                break;
        }
    }

    return 0;
}
