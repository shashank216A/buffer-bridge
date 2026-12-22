# buffer-bridge

[![CI](https://github.com/OWNER/buffer-bridge/actions/workflows/ci.yml/badge.svg)](https://github.com/OWNER/buffer-bridge/actions/workflows/ci.yml)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-blue.svg)](https://isocpp.org/)
[![POSIX Threads](https://img.shields.io/badge/pthreads-POSIX-green.svg)](https://pubs.opengroup.org/onlinepubs/9699919799/)
[![Sanitizers](https://img.shields.io/badge/TSan%20%7C%20ASan%20%7C%20UBSan-ready-brightgreen.svg)](#sanitizers--verification)
[![Docker](https://img.shields.io/badge/Docker-Ubuntu%2024.04-2496ED.svg)](Dockerfile)

**`buffer-bridge`** is a production-grade C++17 multithreaded producer-consumer synchronization engine and benchmarking suite built directly on POSIX threads (`pthread.h`). It features strict RAII wrappers, dual backpressure policies (`BLOCK` and `DROP_OLDEST`), lock-ordered deadlock freedom, async-signal-safe graceful shutdown, live terminal telemetry, latency percentiles (with reservoir sampling above 1M items), structured JSON/CSV exports, and automated GCC/Clang/TSan/ASan CI.

---

## Architecture

```mermaid
flowchart LR
    subgraph Producers["Producer Workers (pthread)"]
        P0["Producer 0"]
        P1["Producer 1"]
        PN["Producer N-1"]
    end

    subgraph Engine["BoundedBuffer&lt;WorkItem&gt;"]
        direction TB
        M["PthreadMutex (single lock domain)"]
        R["Circular Ring Buffer\nstd::vector&lt;std::optional&lt;T&gt;&gt;\nhead_ / tail_ / count_"]
        CV["PthreadCond\nnot_full_ / not_empty_\n(CLOCK_MONOTONIC)"]
        POL["OverflowPolicy\nBLOCK | DROP_OLDEST"]
        M --- R
        R --- CV
        R --- POL
    end

    subgraph Consumers["Consumer Workers (pthread)"]
        C0["Consumer 0"]
        C1["Consumer 1"]
        CM["Consumer M-1"]
    end

    subgraph Telemetry["Observability & Control"]
        SIG["sigaction\n(SIGINT / SIGTERM)\nvolatile sig_atomic_t"]
        MET["MetricsCollector\nmin / avg / p95 / p99 / max\nJSON / CSV Export"]
        LOG["Mutex-Synced Logger\nDEBUG | INFO | WARN | ERROR | QUIET"]
        DASH["Live Terminal Dashboard\nOccupancy Bar & Rolling Rate"]
    end

    P0 & P1 & PN -->|"push(item)"| R
    R -->|"pop() / std::optional"| C0 & C1 & CM
    SIG -.->|"poll -> shutdown(drain)"| Engine
    Engine --> MET
    Engine --> DASH
    Engine --> LOG
```

### Circular Ring Buffer Layout

```text
Capacity = 8, count = 4 (wrap-around state)

Index:   [ 0 ] [ 1 ] [ 2 ] [ 3 ] [ 4 ] [ 5 ] [ 6 ] [ 7 ]
Slot:    [ D ] [ . ] [ . ] [ . ] [ . ] [ A ] [ B ] [ C ]
                 ^                       ^
               tail_                   head_
           (next push)             (next pop)

Invariant (holds under mutex and at every quiescent point):
  total_pushed == total_popped + total_dropped + count
```

---

## Synchronization & Safety Guarantees

- **Strict RAII Resource Management:** `PthreadMutex`, `PthreadCond`, and `MutexGuard` are non-copyable, non-movable wrappers around `pthread_mutex_t` and `pthread_cond_t`, ensuring deterministic init/destroy with zero leaked handles—even when exceptions unwind the stack.
- **Deadlock Freedom:** Every mutation and predicate check on the ring buffer acquires a **single** mutex (`mutex_`), establishing a trivial total lock order with zero nested lock inversions.
- **Spurious Wakeup & Lost Wakeup Immunity:** All `pthread_cond_wait()` calls sit inside `while`-loops testing exact state predicates (`count_ == capacity_`, `count_ == 0`, `producers_closed_`, `aborted_`). Every push signals `not_empty_` and every pop in `BLOCK` mode signals `not_full_`, preventing Mesa-monitor lost-wakeup races.
- **Move-Only & Immediate Destruction:** Backing slots use `std::vector<std::optional<T>>`, so items are destroyed immediately upon dequeue or `DROP_OLDEST` eviction with zero uninitialized memory or manual placement-new hazards.
- **Async-Signal-Safe Shutdown:** The `SIGINT`/`SIGTERM` handler (`sa_flags = 0`, no `SA_RESTART`) **only** updates a `volatile sig_atomic_t` flag—never calling `pthread_cond_broadcast()`, `malloc()`, or `stdio` inside signal context. The monitor loop wakes immediately and executes `shutdown(drain)` on first `Ctrl+C` (stops producers, drains remaining items) or `shutdown(false)` on second `Ctrl+C` (immediate abort).
- **Exception-Safe POSIX Workers:** `ThreadEngine` catches all exceptions before they cross the `extern "C"` pthread boundary, rolls back already-spawned threads on partial `pthread_create()` failure, and automatically closes the ring when the last producer exits.
- **Zero-Allocation Steady-State Telemetry:** `MetricsCollector` records exact enqueue-to-dequeue latency (`std::chrono::steady_clock`) up to 1,000,000 samples and automatically switches to Algorithm R reservoir sampling beyond that cap while keeping exact running `min`, `avg`, and `max`.

---

## Project Layout

```text
buffer-bridge/
├── .github/workflows/ci.yml        # GCC & Clang matrix + CMake + TSan + ASan/UBSan CI
├── include/buffer_bridge/
│   ├── pthread_raii.hpp            # RAII wrappers for pthread_mutex_t, pthread_cond_t, MutexGuard
│   ├── bounded_buffer.hpp          # Templated BoundedBuffer<T> (BLOCK & DROP_OLDEST)
│   ├── metrics.hpp                 # Atomic/mutex collector, percentiles, JSON & CSV exports
│   ├── logger.hpp                  # Mutex-synchronized structured terminal logger
│   ├── thread_pool.hpp             # POSIX ThreadEngine orchestration & WorkerContext
│   └── cli_parser.hpp              # Strict CLI flag parser & usage text
├── src/
│   ├── logger.cpp
│   ├── metrics.cpp
│   ├── cli_parser.cpp
│   ├── thread_pool.cpp
│   └── main.cpp                    # Signals, live occupancy bar, summary, --benchmark mode
├── tests/
│   ├── test_bounded_buffer.cpp     # Unit tests (FIFO, wrap-around, DROP_OLDEST, shutdown, CLI, export)
│   └── test_stress.cpp             # 8x8 50k MPMC exact checksum/seen-bit verification & abort tests
├── scripts/benchmark.py            # Optional Python stdlib benchmark wrapper
├── CMakeLists.txt
├── Makefile
├── Dockerfile
├── .gitignore
└── README.md
```

---

## CLI Flag Reference

| Flag | Default | Description |
|:-----|:--------|:------------|
| `--producers <n>` | `4` | Number of producer threads (`1..256`) |
| `--consumers <n>` | `4` | Number of consumer threads (`1..256`) |
| `--capacity <n>` | `16` | Ring buffer capacity (`1..1048576`) |
| `--items <n>` | `1000` | Total items to produce (`50000` default in `--benchmark` mode) |
| `--policy <mode>` | `block` | Backpressure mode: `block` or `drop_oldest` (`drop-oldest` also accepted) |
| `--producer-delay-ms <ms>` | `0` | Simulated per-item producer delay (`0..60000`) |
| `--consumer-delay-ms <ms>` | `0` | Simulated per-item consumer delay (`0..60000`) |
| `--log-level <level>` | `info` | Verbosity: `debug`, `info`, `warn`, `error`, or `quiet` |
| `--export-csv <path>` | *(none)* | Write run metrics (or benchmark matrix) to CSV |
| `--export-json <path>` | *(none)* | Write run metrics (or benchmark matrix) to JSON |
| `--benchmark` | `false` | Run built-in sweep across capacities `{4, 16, 64, 256}` and threads `{1x1, 2x2, 4x4, 8x8}` |
| `--no-dashboard` | `false` | Disable live interactive terminal occupancy bar |
| `-h`, `--help` | — | Print help menu and exit |

Both `--flag value` and `--flag=value` syntax are supported.

---

## Sample Terminal Output

```text
[17:24:10.112] INFO  [main] Starting engine: 4P x 4C, capacity=16, items=50000, policy=block
[████████░░░░░░░░] 8/16 ( 50%) | P:4 C:4 | In:24,812 Out:24,804 Drop:0 | 1,412,300 items/s

==================== buffer-bridge summary ====================
  Config          : 4P x 4C | cap=16 | policy=block | items=50,000
  Status          : COMPLETED
  Produced        : 50,000
  Consumed        : 50,000
  Dropped         : 0
  Residual        : 0
  Invariant Check : PASS (produced == consumed + dropped + residual)
  Peak Occupancy  : 16/16
  Waits (P / C)   : <measured> / <measured> (total: <measured>)
  Elapsed         : <measured> s
  Throughput      : <measured> items/s
  Latency (us)    : min=<...> | avg=<...> | p95=<...> | p99=<...> | max=<...>
===============================================================
```

---

## Benchmark Matrix *(run locally to populate)*

Run `./bin/buffer-bridge --benchmark --items 50000 --export-json bench.json --export-csv bench.csv` or `python3 scripts/benchmark.py` and paste the measured output below:

| Threads | Capacity | Policy | Produced | Consumed | Dropped | Throughput (items/s) | Avg (us) | P95 (us) | P99 (us) | Waits |
|--------:|---------:|:-------|---------:|---------:|--------:|---------------------:|---------:|---------:|---------:|------:|
| 1x1 | 4 | block | 50000 | 50000 | 0 | *TBD* | *TBD* | *TBD* | *TBD* | *TBD* |
| 1x1 | 16 | block | 50000 | 50000 | 0 | *TBD* | *TBD* | *TBD* | *TBD* | *TBD* |
| 1x1 | 64 | block | 50000 | 50000 | 0 | *TBD* | *TBD* | *TBD* | *TBD* | *TBD* |
| 1x1 | 256 | block | 50000 | 50000 | 0 | *TBD* | *TBD* | *TBD* | *TBD* | *TBD* |
| 2x2 | 16 | block | 50000 | 50000 | 0 | *TBD* | *TBD* | *TBD* | *TBD* | *TBD* |
| 4x4 | 64 | block | 50000 | 50000 | 0 | *TBD* | *TBD* | *TBD* | *TBD* | *TBD* |
| 8x8 | 256 | block | 50000 | 50000 | 0 | *TBD* | *TBD* | *TBD* | *TBD* | *TBD* |

*(Latency is measured end-to-end from producer enqueue submission to consumer dequeue receipt via `std::chrono::steady_clock`.)*

---

## Build & Run

### Option 1: Linux / WSL (Make)

```bash
make build
make test
make run

# Custom run with telemetry exports
./bin/buffer-bridge --producers 8 --consumers 8 --capacity 32 --items 50000 \
  --policy block --export-json metrics.json --export-csv metrics.csv

# Real-time telemetry mode (DROP_OLDEST)
./bin/buffer-bridge --producers 8 --consumers 2 --capacity 8 --items 20000 \
  --policy drop_oldest --consumer-delay-ms 1

# Built-in benchmark matrix
make benchmark
```

### Option 2: CMake

```bash
cmake -S . -B build/cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build/cmake -j
ctest --test-dir build/cmake --output-on-failure
./build/cmake/buffer-bridge --producers 4 --consumers 4 --capacity 16 --items 10000
```

### Option 3: Docker (Windows without WSL)

```bash
docker build -t buffer-bridge .
docker run --rm buffer-bridge
docker run --rm buffer-bridge ./bin/buffer-bridge --benchmark --items 50000
docker run --rm buffer-bridge make tsan
docker run --rm buffer-bridge make asan
```

### Sanitizers & Verification

```bash
# ThreadSanitizer (data races & lock-order checks)
make tsan

# AddressSanitizer + UndefinedBehaviorSanitizer + LeakSanitizer
make asan

# Strict Clang build
make clean && make CXX=clang++ CXXFLAGS="-std=c++17 -pthread -Wall -Wextra -Wpedantic -Werror -O2" test

# CMake sanitizer build
cmake -S . -B build/tsan-cmake -DBUFFER_BRIDGE_ENABLE_TSAN=ON
cmake --build build/tsan-cmake -j && ctest --test-dir build/tsan-cmake --output-on-failure
```

---

## License

MIT
