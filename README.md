# HFT Maze v3 — Hardened Low-Latency Multiplayer Engine

[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)](https://en.cppreference.com/w/cpp/20)
[![ENet](https://img.shields.io/badge/networking-ENet%20UDP-green)]()
[![FTXUI](https://img.shields.io/badge/UI-FTXUI%20Terminal-purple)]()
[![License: MIT](https://img.shields.io/badge/license-MIT-yellow)](LICENSE)

A cross-platform multiplayer terminal maze game built with production-style low-latency C++20: single-owner lock-free networking, slab-backed ENet packet allocation, calibrated hardware TSC timing, deterministic replay verification, security hardening, and continuous ASan/UBSan/TSan testing.

![Architecture Diagram](docs/architecture.svg)

---

## Measured Performance (Local Windows x64, Release, TSC @ 2.19 GHz)

### Core Primitive Microbenchmarks (`latency_bench`)

| Benchmark | p50 | p99 |
|-----------|-----|-----|
| `HighResClock::now_ns()` back-to-back | `13 ns` | `17 ns` |
| `SPSCQueue` single-thread push + pop (zero-copy) | `18 ns` | `31 ns` |
| `SPSCQueue` cross-thread ping-pong RTT | `189 ns` | `193 ns` |
| `SeqLock<1188B>` read under continuous writer load | `28 ns` | *(contention-heavy microbench)* |
| `ObjectPool<8B>` allocate + deallocate | `26 ns` | `27 ns` |

### 32-Client End-to-End UDP Load Test (`maze_server --tick-rate 240 --busy-poll` + `load_gen`)

| Metric | Result |
|--------|--------|
| Concurrent real UDP clients | `32` (`15 moves/s/client`, `23,068` snapshots received) |
| Wire RTT (`HDRHistogram`, `1,436` samples) | `min 1.68 ms` / `p50 2.75 ms` / `p99 7.51 ms` / `max 7.51 ms` |
| Server tick processing (`1,200` ticks, `0` overruns) | `p50 1.70 us` / `p95 3.52 us` / `p99 10.50 us` / `max 63.69 us` |
| Server ENet slab hit rate | `100.0%` (`29,051 / 29,053`, `2` startup fallbacks) |
| Client ENet slab hit rate (32 hosts) | `100.0%` (`73,398 / 73,430`, `32` startup fallbacks) |
| Deterministic replay (`maze_replay`) | Bit-exact FNV-1a match across `2,368` recorded events (`384` ticks) |

---

## Engineering Highlights

| Area | Files | Details |
|------|-------|---------|
| **Single-Owner ENet + Zero-Alloc Packets** | [`enet_alloc.cpp`](src/net/enet_alloc.cpp), [`net_server.cpp`](src/net/net_server.cpp), [`net_client.cpp`](src/net/net_client.cpp) | `std::call_once` slab callbacks (`SegregatedSlabAllocator`) + `ENET_PACKET_FLAG_NO_ALLOCATE` pre-allocated payload pools, generational `session_id` slot handles, tunable `SO_RCVBUF`/`SO_SNDBUF`, hybrid adaptive/busy polling |
| **Hardened Wire Protocol v2** | [`protocol.h`](src/core/protocol.h) | Little-endian `static_assert`, exact `payload_len` validation, `PROTOCOL_VERSION` enforcement on `Join`, ANSI-escape username sanitization, max `StateSnap` `1,192 B` (`<= 1,200 B` UDP budget) |
| **Pure Deterministic Simulation** | [`game_sim.h`](src/server/game_sim.h), [`game_sim.cpp`](src/server/game_sim.cpp) | Decoupled `maze_sim` library with zero ENet/thread dependencies, fixed-point integer token-bucket rate limiting (`8` burst, `20/s`), zero-alloc flat-array BFS bots, and rolling FNV-1a state hashing |
| **Event Journal & Replay Verifier** | [`journal.h`](src/core/journal.h), [`replay_tool.cpp`](src/tools/replay_tool.cpp) | Binary append-only journal (`--record`) verified bit-for-bit by `maze_replay` |
| **Calibrated TSC Clock** | [`clock.h`](src/core/clock.h) | `RDTSCP` (`x86_64`) / `CNTVCT_EL0` (`ARM64`) calibrated against `steady_clock` with pure ISO C++20 integer multiply-shift scaling |
| **Lock-Free Primitives & Telemetry** | [`spsc_queue.h`](src/core/spsc_queue.h), [`seqlock.h`](src/core/seqlock.h), [`object_pool.h`](src/core/object_pool.h), [`hdr_histogram.h`](src/core/hdr_histogram.h) | Cached-index SPSC ring buffer, C++20 atomic-word SeqLock (ARM64-safe), 64-bit tagged ABA-safe `ObjectPool`, and zero-eviction 4 KB HDR log-linear histogram |
| **Client Prediction & HUD** | [`game_client.cpp`](src/client/game_client.cpp) | Frame-0 local prediction, authoritative sequence reconciliation, live color-coded RTT (`last`/`p50`/`p99`), adaptive full-maze/viewport camera, breadcrumb trail, podium & disconnect screens |
| **Sanitizers, Loopback & Fuzzing** | [`test_integration_udp.cpp`](tests/test_integration_udp.cpp), [`test_game_sim.cpp`](tests/test_game_sim.cpp), [`fuzz_protocol.cpp`](fuzz/fuzz_protocol.cpp), [`release.yml`](.github/workflows/release.yml) | Real ephemeral-port UDP loopback tests, **ASan + UBSan** and **ThreadSanitizer (TSan)** Linux CI jobs, and optional `libFuzzer` harness |

---

## Build & Run

### Build (CMake Presets or manual)
```bash
# Release
cmake --preset release
cmake --build --preset release --parallel
ctest --preset release

# Sanitizers (Linux/macOS)
cmake --preset asan-ubsan && cmake --build --preset asan-ubsan --target maze_tests maze_replay && ctest --preset asan-ubsan
cmake --preset tsan       && cmake --build --preset tsan       --target maze_tests maze_replay && ctest --preset tsan

# Optional libFuzzer harness (requires Clang)
cmake -B build-fuzz -DCMAKE_CXX_COMPILER=clang++ -DMAZE_ENABLE_FUZZ=ON
cmake --build build-fuzz --target fuzz_protocol
./build-fuzz/fuzz_protocol -max_total_time=60
```

### Play Locally
```bash
# Terminal 1 — Start server with 3 BFS bots & deterministic recording
./build/Release/maze_server --port 8080 --bots 3 --tick-rate 64 --duration 120 --record match.mzg

# Terminal 2 — Join as a player (instant prediction + live RTT HUD)
./build/Release/maze_client 127.0.0.1 --port 8080 --name Alice

# Replay & verify the recorded match bit-for-bit
./build/Release/maze_replay match.mzg
```
*(Single-config Ninja/Make builds place executables directly under `./build/`.)*

### Load Testing
```bash
./build/Release/maze_server --port 8080 --tick-rate 240 --busy-poll --duration 10
./build/Release/load_gen --host 127.0.0.1 --port 8080 --clients 32 --duration 5 --rate 15
```

### Controls
| Key | Action |
|-----|--------|
| `W` / `A` / `S` / `D` or Arrow keys | Move |
| `Q` | Quit |

---

## OS Tuning Notes
- **Windows:** `enet_initialize()` requests 1 ms timer resolution (`timeBeginPeriod(1)`); use `--core <n>` and `--busy-poll` for minimal jitter.
- **Linux:** Raise UDP limits if testing large bursts (`sudo sysctl -w net.core.rmem_max=16777216 net.core.wmem_max=16777216`), pin via `--core <n>` or `taskset`, and optionally run under `chrt -f 50`.

---

## License

[MIT](LICENSE)
