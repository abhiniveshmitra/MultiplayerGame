# HFT Maze v2 — Low-Latency Multiplayer Terminal Game

[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)](https://en.cppreference.com/w/cpp/20)
[![ENet](https://img.shields.io/badge/networking-ENet%20UDP-green)]()
[![FTXUI](https://img.shields.io/badge/UI-FTXUI%20Terminal-purple)]()
[![Lock-Free](https://img.shields.io/badge/concurrency-lock--free-red)]()

A cross-platform multiplayer terminal maze game built with real HFT-adjacent C++20 patterns: calibrated hardware TSC timing, lock-free inter-thread communication, zero-fragmentation binary packets, single-owner networking, client-side prediction with authoritative reconciliation, and a live telemetry HUD.

---

## Architecture

```
maze_server (zero mutexes, zero hot-loop heap allocs, zero hot-loop stdout flushes)
┌──────────────────────────────────────────────────────────────────────────────┐
│  ENet Thread (sole owner of ENetHost* + peer table)                          │
│    ├─ Inbound packets  ──► SPSCQueue<NetCommand, 4096> ──► Game Loop (64Hz)  │
│    ├─ Outbound control ◄── SPSCQueue<OutboundCmd, 1024> ◄─ Game Loop         │
│    └─ Outbound state   ◄── SeqLock<WorldSnapshot>       ◄─ Game Loop         │
│                            (conflated feed, <= 1,192B MTU packet)            │
└──────────────────────────────────────────────────────────────────────────────┘

maze_client (zero mutexes, instant local prediction + server reconciliation)
┌──────────────────────────────────────────────────────────────────────────────┐
│  ENet Thread (sole owner of ENetHost* / ENetPeer*)                           │
│    ├─ Inbound snapshots ──► SeqLock<ClientSnapshot>  ──► FTXUI Render Loop   │
│    ├─ Inbound control   ──► SPSCQueue<ControlEvent>  ──► (instant wakeup)    │
│    └─ Outbound moves    ◄── SPSCQueue<OutboundMsg>   ◄── Input (WASD/Arrows) │
└──────────────────────────────────────────────────────────────────────────────┘
```

### Core Techniques

| Technique | File | Details |
|-----------|------|---------|
| **Calibrated TSC Clock** | [`clock.h`](src/core/clock.h) | RDTSCP (`x86_64`) / `CNTVCT_EL0` (`ARM64`) calibrated against `steady_clock` with ISO C++20 integer fixed-point multiply-shift (falls back automatically if unstable) |
| **Lock-Free SPSC Queue** | [`spsc_queue.h`](src/core/spsc_queue.h) | Cache-line padded (`64B` x86 / `128B` Apple Silicon), cached shadow indices (`tail_cache_` / `head_cache_`), acquire/release ordering, zero-copy `try_pop(T&)` |
| **Atomic-Word SeqLock** | [`seqlock.h`](src/core/seqlock.h) | C++20 memory-model-sound (ARM64 & x86 safe) via relaxed `atomic<uint64_t>` words + release/acquire fences and `try_load_if_newer()` |
| **ABA-Safe Object Pool** | [`object_pool.h`](src/core/object_pool.h) | 64-bit tagged `(index, generation)` Treiber free-list stack |
| **Lock-Free MPSC Queue** | [`mpsc_queue.h`](src/core/mpsc_queue.h) | Intrusive Vyukov queue with wait-free producer exchange |
| **Latency Percentile Tracker** | [`latency_stats.h`](src/core/latency_stats.h) | Zero-alloc fixed ring buffer tracking `min`, `mean`, `p50`, `p95`, `p99`, `p99.9`, `max` |
| **Zero-Fragmentation Protocol v2** | [`protocol.h`](src/core/protocol.h) | Packed binary structs; max 32-player `StateSnap` is `1,192 bytes` (`static_assert <= 1200B` UDP budget). Echoes `last_ack_seq` + `last_client_ts_us` per player for reconciliation & exact RTT |
| **Single-Owner ENet + Adaptive Poll** | [`net_server.cpp`](src/net/net_server.cpp), [`net_client.cpp`](src/net/net_client.cpp) | Generational `session_id` handles prevent stale packet mix-ups; hybrid spin-then-sleep (`--busy-poll` for full spin) |
| **Prediction & Reconciliation** | [`game_client.cpp`](src/client/game_client.cpp) | Frame-0 local movement against cached maze; replays unacked moves on authoritative snapshot arrival |
| **Braided Loop Maze + Bots** | [`maze_generator.cpp`](src/server/maze_generator.cpp), [`game_server.cpp`](src/server/game_server.cpp) | Iterative DFS with dead-end loop braiding, 3 simultaneous treasures (`★ Gold +3`, `◆ Gem +1`), optional `--bots N` AI racers |

---

## Measured Benchmarks (Local Windows x64, Release, TSC @ 2.19 GHz)

| Benchmark | p50 | p99 |
|-----------|-----|-----|
| `HighResClock::now_ns()` back-to-back | `13 ns` | `17 ns` |
| `SPSCQueue` single-thread push + pop (zero-copy) | `18 ns` | `31 ns` |
| `SPSCQueue` cross-thread ping-pong RTT | `189 ns` | `193 ns` |
| `SeqLock<1188B>` read under continuous writer load | `28 ns` | *(contention-heavy microbench)* |
| `ObjectPool<8B>` allocate + deallocate | `26 ns` | `27 ns` |
| `maze_server` tick processing (`64 Hz`, `3 bots`, `21x21`) | `2.09 us` | `9.03 us` (`0` overruns / `320` ticks) |

---

## Build & Run

### Prerequisites
- CMake >= 3.20
- C++20 compiler (MSVC 2022+, GCC 11+, Clang 14+)
- Dependencies (`ENet v1.3.17`, `FTXUI v5.0.0`, `GoogleTest v1.14.0`) are fetched automatically via `FetchContent`.

### Build
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
```

### Play Locally (with AI Bots!)
```bash
# Terminal 1 — Start server with 3 AI racers
./build/Release/maze_server --port 8080 --bots 3 --tick-rate 64 --duration 120

# Terminal 2 — Join as a player (instant prediction + live RTT HUD)
./build/Release/maze_client 127.0.0.1 --port 8080 --name Alice
```
*(On single-config Ninja/Make builds, executables live at `./build/maze_server` and `./build/maze_client`.)*

### Server Flags
```
--port <port>        UDP port (default: 8080)
--tick-rate <hz>     Simulation rate, 10..240 Hz (default: 64)
--maze-size <n>      Maze width/height, odd 9..41 (default: 21)
--duration <secs>    Match length in seconds (default: 120)
--seed <n>           Deterministic maze seed (default: random)
--bots <n>           Built-in AI racers (default: 0)
--core <n>           Pin game loop thread to CPU core (Linux/Windows)
--busy-poll          Dedicated spin-wait on net & game threads
```

### Controls
| Key | Action |
|-----|--------|
| `W` / `A` / `S` / `D` or Arrow keys | Move |
| `Q` | Quit |

---

## Tests & Benchmarks

```bash
ctest --test-dir build -C Release --output-on-failure
./build/Release/latency_bench
```

---

## License

MIT
