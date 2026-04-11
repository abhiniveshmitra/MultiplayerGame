# ⚡ HFT-Grade Multiplayer Maze Game

[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)](https://en.cppreference.com/w/cpp/20)
[![ENet](https://img.shields.io/badge/networking-ENet%20UDP-green)]()
[![FTXUI](https://img.shields.io/badge/UI-FTXUI%20Terminal-purple)]()
[![Lock-Free](https://img.shields.io/badge/concurrency-lock--free-red)]()

A multiplayer terminal maze game built with **HFT-style C++** — demonstrating lock-free data structures, zero-copy binary protocols, sub-microsecond latencies, and cross-platform networking.

![Terminal Screenshot](docs/screenshot.png)

---

## 🏗️ HFT Techniques Demonstrated

| Technique | File | Description |
|-----------|------|-------------|
| **Lock-Free SPSC Queue** | [`spsc_queue.h`](src/core/spsc_queue.h) | Cache-line padded ring buffer with acquire/release ordering |
| **Lock-Free MPSC Queue** | [`mpsc_queue.h`](src/core/mpsc_queue.h) | Vyukov's algorithm — multiple network threads → single game loop |
| **SeqLock** | [`seqlock.h`](src/core/seqlock.h) | Writer never blocks; readers retry on torn reads |
| **Object Pool** | [`object_pool.h`](src/core/object_pool.h) | CAS-based free list — zero heap allocation in hot path |
| **Zero-Copy Binary Protocol** | [`protocol.h`](src/core/protocol.h) | `#pragma pack` POD structs — deserialization = `reinterpret_cast` |
| **Cache-Line Padding** | [`aligned_atomic.h`](src/core/aligned_atomic.h) | Prevents false sharing between cores |
| **rdtsc Clock** | [`clock.h`](src/core/clock.h) | CPU timestamp counter for sub-nanosecond timing |
| **Core Pinning** | [`server_main.cpp`](src/server/server_main.cpp) | `SetThreadAffinityMask` / `sched_setaffinity` |
| **Fixed-Timestep + Spin-Wait** | [`game_server.cpp`](src/server/game_server.cpp) | Sleep then spin for deterministic sub-ms tick precision |
| **Sequence-Based Move Ordering** | [`game_server.cpp`](src/server/game_server.cpp) | Rejects out-of-order moves like HFT order dedup |

---

## 🚀 Quick Start

### Prerequisites

- **CMake ≥ 3.20**
- **C++20 compiler** (MSVC 2022, GCC 11+, Clang 14+)
- All other dependencies are fetched automatically via CMake

### Build

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
```

### Run

**Terminal 1 — Start Server:**
```bash
./build/Release/maze_server --port 8080 --maze-size 21 --duration 120
```

**Terminal 2 — Join as Client:**
```bash
./build/Release/maze_client 127.0.0.1 --port 8080 --name Alice
```

**Terminal 3 — Another Client:**
```bash
./build/Release/maze_client 127.0.0.1 --port 8080 --name Bob
```

### Play Over Network

Replace `127.0.0.1` with the server's IP address. Forward port 8080/UDP on the server's firewall.

---

## 🎮 Controls

| Key | Action |
|-----|--------|
| `W` / `↑` | Move up |
| `A` / `←` | Move left |
| `S` / `↓` | Move down |
| `D` / `→` | Move right |
| `Q` | Quit |

---

## 🏛️ Architecture

```
┌─── maze_server ──────────────────────────────────┐
│  ENet Thread ──→ MPSC Queue ──→ Game Loop (64Hz) │
│                                    │              │
│                              SeqLock Snapshot     │
│                                    │              │
│  ENet Broadcast ←── FlatBuf Serializer ←──┘      │
└──────────────────────────────────────────────────┘

┌─── maze_client ──────────────────────────────────┐
│  ENet Thread ──→ SPSC Queue ──→ FTXUI Renderer   │
│  Input Thread ──→ atomic<Dir> ──→ ENet Send      │
└──────────────────────────────────────────────────┘
```

---

## 🧪 Testing

```bash
# Unit tests (SPSC, MPSC, SeqLock, Protocol)
cmake --build build --target maze_tests --config Release
./build/Release/maze_tests

# Latency benchmark
cmake --build build --target latency_bench --config Release
./build/Release/latency_bench
```

---

## 📦 Download Pre-Built Release

Go to [Releases](https://github.com/abhiniveshmitra/MultiplayerGame/releases) and download the package for your platform.

---

## 📂 Project Structure

```
├── CMakeLists.txt          # Build system with FetchContent
├── src/
│   ├── core/               # Lock-free data structures & protocol
│   │   ├── spsc_queue.h    # SPSC ring buffer
│   │   ├── mpsc_queue.h    # MPSC queue (Vyukov's)
│   │   ├── seqlock.h       # Sequence lock
│   │   ├── object_pool.h   # Lock-free object pool
│   │   ├── aligned_atomic.h# Cache-line padding
│   │   ├── clock.h         # High-res timing
│   │   └── protocol.h      # Binary wire protocol
│   ├── net/                # ENet networking layer
│   ├── server/             # Game server + maze generator
│   └── client/             # FTXUI terminal client
├── tests/                  # Google Test unit tests
├── bench/                  # Latency benchmarks
└── .github/workflows/      # CI/CD pipeline
```

---

## 📃 License

MIT
