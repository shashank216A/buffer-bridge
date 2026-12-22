#include "buffer_bridge/bounded_buffer.hpp"
#include "buffer_bridge/logger.hpp"
#include "buffer_bridge/thread_pool.hpp"

#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int g_tests_run = 0;
int g_tests_failed = 0;

struct TestFailure : std::runtime_error {
    explicit TestFailure(const std::string& msg) : std::runtime_error(msg) {}
};

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            throw TestFailure(std::string("Line ") + std::to_string(__LINE__) +                    \
                              ": CHECK failed: " #cond);                                           \
        }                                                                                          \
    } while (0)

#define CHECK_EQ(actual, expected)                                                                 \
    do {                                                                                           \
        const auto _a = (actual);                                                                  \
        const auto _e = (expected);                                                                \
        if (!(_a == _e)) {                                                                         \
            throw TestFailure(std::string("Line ") + std::to_string(__LINE__) +                    \
                              ": CHECK_EQ failed: " #actual " != " #expected);                     \
        }                                                                                          \
    } while (0)

void run_test(const char* name, const std::function<void()>& fn) {
    ++g_tests_run;
    try {
        fn();
        std::cout << "[PASS] " << name << "\n";
    } catch (const std::exception& ex) {
        ++g_tests_failed;
        std::cerr << "[FAIL] " << name << " -> " << ex.what() << "\n";
    } catch (...) {
        ++g_tests_failed;
        std::cerr << "[FAIL] " << name << " -> unknown exception\n";
    }
}

struct StressItem {
    std::uint64_t id = 0;
    std::uint64_t value = 0;
};

std::uint64_t deterministic_value(std::uint64_t id) noexcept {
    std::uint64_t x = id + 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

struct StressShared {
    buffer_bridge::BoundedBuffer<StressItem>* buffer = nullptr;
    std::uint64_t total_items = 0;
    std::atomic<std::uint64_t> next_id{0};
    std::atomic<std::size_t> remaining_producers{0};

    std::atomic<std::uint64_t> produced_count{0};
    std::atomic<std::uint64_t> consumed_count{0};
    std::atomic<std::uint64_t> dropped_count{0};
    std::atomic<std::uint64_t> produced_sum{0};
    std::atomic<std::uint64_t> consumed_sum{0};
    std::atomic<std::uint64_t> produced_xor{0};
    std::atomic<std::uint64_t> consumed_xor{0};
    std::atomic<std::uint64_t> duplicate_or_oob{0};

    std::vector<std::atomic<std::uint8_t>>* seen = nullptr;
};

extern "C" void* stress_producer_entry(void* arg) {
    auto* shared = static_cast<StressShared*>(arg);
    while (true) {
        const std::uint64_t id = shared->next_id.fetch_add(1, std::memory_order_relaxed);
        if (id >= shared->total_items) {
            break;
        }
        const StressItem item{id, deterministic_value(id)};
        const auto status = shared->buffer->push(item);
        if (status == buffer_bridge::PushStatus::CLOSED) {
            break;
        }
        shared->produced_count.fetch_add(1, std::memory_order_relaxed);
        shared->produced_sum.fetch_add(item.value, std::memory_order_relaxed);
        shared->produced_xor.fetch_xor(item.value, std::memory_order_relaxed);
        if (status == buffer_bridge::PushStatus::DROPPED_OLDEST) {
            shared->dropped_count.fetch_add(1, std::memory_order_relaxed);
        }
    }

    if (shared->remaining_producers.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        shared->buffer->close();
    }
    return nullptr;
}

extern "C" void* stress_consumer_entry(void* arg) {
    auto* shared = static_cast<StressShared*>(arg);
    StressItem item{};
    while (shared->buffer->pop(item)) {
        if (item.id >= shared->total_items || item.value != deterministic_value(item.id)) {
            shared->duplicate_or_oob.fetch_add(1, std::memory_order_relaxed);
        } else if (shared->seen != nullptr) {
            const std::uint8_t prev =
                (*shared->seen)[static_cast<std::size_t>(item.id)].fetch_add(1, std::memory_order_relaxed);
            if (prev != 0) {
                shared->duplicate_or_oob.fetch_add(1, std::memory_order_relaxed);
            }
        }
        shared->consumed_count.fetch_add(1, std::memory_order_relaxed);
        shared->consumed_sum.fetch_add(item.value, std::memory_order_relaxed);
        shared->consumed_xor.fetch_xor(item.value, std::memory_order_relaxed);
    }
    return nullptr;
}

void run_block_stress_case(std::size_t num_producers,
                           std::size_t num_consumers,
                           std::size_t capacity,
                           std::uint64_t total_items) {
    buffer_bridge::BoundedBuffer<StressItem> buf(capacity, buffer_bridge::OverflowPolicy::BLOCK);
    std::vector<std::atomic<std::uint8_t>> seen(static_cast<std::size_t>(total_items));
    for (auto& slot : seen) {
        slot.store(0, std::memory_order_relaxed);
    }

    StressShared shared;
    shared.buffer = &buf;
    shared.total_items = total_items;
    shared.remaining_producers.store(num_producers, std::memory_order_release);
    shared.seen = &seen;

    std::vector<pthread_t> producers(num_producers);
    std::vector<pthread_t> consumers(num_consumers);

    for (std::size_t i = 0; i < num_consumers; ++i) {
        CHECK_EQ(pthread_create(&consumers[i], nullptr, stress_consumer_entry, &shared), 0);
    }
    for (std::size_t i = 0; i < num_producers; ++i) {
        CHECK_EQ(pthread_create(&producers[i], nullptr, stress_producer_entry, &shared), 0);
    }

    for (std::size_t i = 0; i < num_producers; ++i) {
        CHECK_EQ(pthread_join(producers[i], nullptr), 0);
    }
    for (std::size_t i = 0; i < num_consumers; ++i) {
        CHECK_EQ(pthread_join(consumers[i], nullptr), 0);
    }

    const auto snap = buf.snapshot();
    CHECK_EQ(shared.produced_count.load(), total_items);
    CHECK_EQ(shared.consumed_count.load(), total_items);
    CHECK_EQ(shared.dropped_count.load(), static_cast<std::uint64_t>(0));
    CHECK_EQ(shared.produced_sum.load(), shared.consumed_sum.load());
    CHECK_EQ(shared.produced_xor.load(), shared.consumed_xor.load());
    CHECK_EQ(shared.duplicate_or_oob.load(), static_cast<std::uint64_t>(0));
    CHECK_EQ(snap.total_pushed, total_items);
    CHECK_EQ(snap.total_popped, total_items);
    CHECK_EQ(snap.total_dropped, static_cast<std::uint64_t>(0));
    CHECK_EQ(snap.size, static_cast<std::size_t>(0));
    CHECK(snap.peak_size <= capacity);

    for (std::size_t i = 0; i < seen.size(); ++i) {
        CHECK_EQ(seen[i].load(std::memory_order_relaxed), static_cast<std::uint8_t>(1));
    }
}

void test_mpmc_8x8_50000_exact_checksum() {
    run_block_stress_case(8, 8, 16, 50000);
}

void test_mpmc_capacity_1_contention() {
    run_block_stress_case(4, 4, 1, 20000);
}

void test_drop_oldest_stress_invariant() {
    constexpr std::size_t kProducers = 8;
    constexpr std::size_t kConsumers = 4;
    constexpr std::size_t kCapacity = 8;
    constexpr std::uint64_t kTotalItems = 50000;

    buffer_bridge::BoundedBuffer<StressItem> buf(kCapacity, buffer_bridge::OverflowPolicy::DROP_OLDEST);
    StressShared shared;
    shared.buffer = &buf;
    shared.total_items = kTotalItems;
    shared.remaining_producers.store(kProducers, std::memory_order_release);
    shared.seen = nullptr;

    std::vector<pthread_t> producers(kProducers);
    std::vector<pthread_t> consumers(kConsumers);

    for (std::size_t i = 0; i < kConsumers; ++i) {
        CHECK_EQ(pthread_create(&consumers[i], nullptr, stress_consumer_entry, &shared), 0);
    }
    for (std::size_t i = 0; i < kProducers; ++i) {
        CHECK_EQ(pthread_create(&producers[i], nullptr, stress_producer_entry, &shared), 0);
    }
    for (std::size_t i = 0; i < kProducers; ++i) {
        CHECK_EQ(pthread_join(producers[i], nullptr), 0);
    }
    for (std::size_t i = 0; i < kConsumers; ++i) {
        CHECK_EQ(pthread_join(consumers[i], nullptr), 0);
    }

    const auto snap = buf.snapshot();
    CHECK_EQ(shared.duplicate_or_oob.load(), static_cast<std::uint64_t>(0));
    CHECK_EQ(snap.total_pushed, kTotalItems);
    CHECK_EQ(snap.size, static_cast<std::size_t>(0));
    CHECK_EQ(snap.total_pushed, snap.total_popped + snap.total_dropped);
    CHECK_EQ(shared.produced_count.load(), shared.consumed_count.load() + shared.dropped_count.load());
    CHECK_EQ(snap.total_dropped, shared.dropped_count.load());
    CHECK_EQ(snap.producer_waits, static_cast<std::uint64_t>(0));  // DROP_OLDEST never blocks producers.
}

void test_engine_end_to_end_8x8_50000() {
    buffer_bridge::Logger logger(buffer_bridge::LogLevel::QUIET, stderr);
    buffer_bridge::EngineConfig cfg;
    cfg.producers = 8;
    cfg.consumers = 8;
    cfg.capacity = 32;
    cfg.total_items = 50000;
    cfg.policy = buffer_bridge::OverflowPolicy::BLOCK;

    buffer_bridge::ThreadEngine engine(cfg, logger);
    engine.start();
    engine.join();

    CHECK(engine.errors().empty());
    const auto snap = engine.snapshot();
    CHECK_EQ(snap.produced, cfg.total_items);
    CHECK_EQ(snap.consumed, cfg.total_items);
    CHECK_EQ(snap.dropped, static_cast<std::uint64_t>(0));
    CHECK_EQ(snap.current_occupancy, static_cast<std::size_t>(0));
    CHECK(snap.peak_occupancy <= cfg.capacity);
    CHECK(snap.throughput_items_per_sec > 0.0);
    CHECK(snap.min_latency_us <= snap.avg_latency_us + 1e-9);
    CHECK(snap.avg_latency_us <= snap.max_latency_us + 1e-9);
    CHECK(snap.p95_latency_us <= snap.p99_latency_us + 1e-9);
    CHECK(snap.p99_latency_us <= snap.max_latency_us + 1e-9);
}

void test_engine_abort_under_load() {
    buffer_bridge::Logger logger(buffer_bridge::LogLevel::QUIET, stderr);
    buffer_bridge::EngineConfig cfg;
    cfg.producers = 4;
    cfg.consumers = 4;
    cfg.capacity = 4;
    cfg.total_items = 10000000ULL;
    cfg.policy = buffer_bridge::OverflowPolicy::BLOCK;
    cfg.consumer_delay_ms = 20;

    buffer_bridge::ThreadEngine engine(cfg, logger);
    engine.start();
    usleep(50000);
    engine.request_stop(false);
    engine.join();

    CHECK(engine.errors().empty());
    CHECK(engine.was_aborted());
    const auto snap = engine.snapshot();
    CHECK_EQ(snap.produced, snap.consumed + snap.dropped + snap.current_occupancy);
}

}  // namespace

int main() {
    std::cout << "=== buffer-bridge concurrency stress tests ===\n";
    run_test("mpmc_8x8_50000_exact_checksum", test_mpmc_8x8_50000_exact_checksum);
    run_test("mpmc_capacity_1_contention", test_mpmc_capacity_1_contention);
    run_test("drop_oldest_stress_invariant", test_drop_oldest_stress_invariant);
    run_test("engine_end_to_end_8x8_50000", test_engine_end_to_end_8x8_50000);
    run_test("engine_abort_under_load", test_engine_abort_under_load);

    std::cout << "\nSummary: " << (g_tests_run - g_tests_failed) << "/" << g_tests_run << " passed.\n";
    return (g_tests_failed == 0) ? 0 : 1;
}
