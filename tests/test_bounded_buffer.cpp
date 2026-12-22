#include "buffer_bridge/bounded_buffer.hpp"
#include "buffer_bridge/cli_parser.hpp"
#include "buffer_bridge/metrics.hpp"

#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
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

void test_zero_capacity_throws() {
    bool threw = false;
    try {
        buffer_bridge::BoundedBuffer<int> buf(0);
        (void)buf;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

void test_fifo_ordering() {
    buffer_bridge::BoundedBuffer<int> buf(8, buffer_bridge::OverflowPolicy::BLOCK);
    CHECK(buf.empty());

    for (int i = 0; i < 8; ++i) {
        CHECK_EQ(buf.push(i * 10), buffer_bridge::PushStatus::OK);
    }
    CHECK(buf.full());
    CHECK_EQ(buf.size(), static_cast<std::size_t>(8));

    for (int i = 0; i < 8; ++i) {
        int val = -1;
        CHECK(buf.pop(val));
        CHECK_EQ(val, i * 10);
    }
    CHECK(buf.empty());

    const auto snap = buf.snapshot();
    CHECK_EQ(snap.total_pushed, static_cast<std::uint64_t>(8));
    CHECK_EQ(snap.total_popped, static_cast<std::uint64_t>(8));
    CHECK_EQ(snap.total_dropped, static_cast<std::uint64_t>(0));
    CHECK_EQ(snap.peak_size, static_cast<std::size_t>(8));
}

void test_wrap_around_indexing() {
    buffer_bridge::BoundedBuffer<int> buf(4, buffer_bridge::OverflowPolicy::BLOCK);
    int next_expected = 0;
    int next_push = 0;

    // Repeatedly push and pop across ring wrap boundaries.
    for (int cycle = 0; cycle < 25; ++cycle) {
        CHECK_EQ(buf.push(next_push++), buffer_bridge::PushStatus::OK);
        CHECK_EQ(buf.push(next_push++), buffer_bridge::PushStatus::OK);
        CHECK_EQ(buf.push(next_push++), buffer_bridge::PushStatus::OK);

        int v = -1;
        CHECK(buf.pop(v));
        CHECK_EQ(v, next_expected++);
        CHECK(buf.pop(v));
        CHECK_EQ(v, next_expected++);

        CHECK_EQ(buf.push(next_push++), buffer_bridge::PushStatus::OK);
        CHECK(buf.pop(v));
        CHECK_EQ(v, next_expected++);
        CHECK(buf.pop(v));
        CHECK_EQ(v, next_expected++);
        CHECK(buf.empty());
    }

    const auto snap = buf.snapshot();
    CHECK_EQ(snap.total_pushed, static_cast<std::uint64_t>(100));
    CHECK_EQ(snap.total_popped, static_cast<std::uint64_t>(100));
    CHECK_EQ(snap.total_dropped, static_cast<std::uint64_t>(0));
    CHECK(snap.peak_size <= static_cast<std::size_t>(4));
}

void test_drop_oldest_policy() {
    buffer_bridge::BoundedBuffer<int> buf(4, buffer_bridge::OverflowPolicy::DROP_OLDEST);

    CHECK_EQ(buf.push(1), buffer_bridge::PushStatus::OK);
    CHECK_EQ(buf.push(2), buffer_bridge::PushStatus::OK);
    CHECK_EQ(buf.push(3), buffer_bridge::PushStatus::OK);
    CHECK_EQ(buf.push(4), buffer_bridge::PushStatus::OK);
    CHECK_EQ(buf.push(5), buffer_bridge::PushStatus::DROPPED_OLDEST);
    CHECK_EQ(buf.push(6), buffer_bridge::PushStatus::DROPPED_OLDEST);
    CHECK_EQ(buf.push(7), buffer_bridge::PushStatus::DROPPED_OLDEST);

    // Oldest three (1, 2, 3) were evicted; newest four (4, 5, 6, 7) remain in FIFO order.
    for (int expected = 4; expected <= 7; ++expected) {
        auto item = buf.pop();
        CHECK(item.has_value());
        CHECK_EQ(*item, expected);
    }

    const auto snap = buf.snapshot();
    CHECK_EQ(snap.total_pushed, static_cast<std::uint64_t>(7));
    CHECK_EQ(snap.total_popped, static_cast<std::uint64_t>(4));
    CHECK_EQ(snap.total_dropped, static_cast<std::uint64_t>(3));
    CHECK_EQ(snap.size, static_cast<std::size_t>(0));
    CHECK_EQ(snap.total_pushed, snap.total_popped + snap.total_dropped + snap.size);
}

void test_move_only_items() {
    buffer_bridge::BoundedBuffer<std::unique_ptr<int>> buf(3, buffer_bridge::OverflowPolicy::BLOCK);
    CHECK_EQ(buf.push(std::make_unique<int>(101)), buffer_bridge::PushStatus::OK);
    CHECK_EQ(buf.push(std::make_unique<int>(202)), buffer_bridge::PushStatus::OK);

    auto first = buf.pop();
    CHECK(first.has_value() && *first != nullptr);
    CHECK_EQ(**first, 101);

    auto second = buf.pop();
    CHECK(second.has_value() && *second != nullptr);
    CHECK_EQ(**second, 202);
}

struct CloseDrainContext {
    buffer_bridge::BoundedBuffer<int>* buffer = nullptr;
    std::vector<int> popped;
    std::atomic<bool> started{false};
};

extern "C" void* close_drain_consumer_entry(void* arg) {
    auto* ctx = static_cast<CloseDrainContext*>(arg);
    ctx->started.store(true, std::memory_order_release);
    int value = 0;
    while (ctx->buffer->pop(value)) {
        ctx->popped.push_back(value);
    }
    return nullptr;
}

void test_close_drains_and_wakes_consumer() {
    buffer_bridge::BoundedBuffer<int> buf(4, buffer_bridge::OverflowPolicy::BLOCK);
    CHECK_EQ(buf.push(11), buffer_bridge::PushStatus::OK);
    CHECK_EQ(buf.push(22), buffer_bridge::PushStatus::OK);
    CHECK_EQ(buf.push(33), buffer_bridge::PushStatus::OK);

    CloseDrainContext ctx;
    ctx.buffer = &buf;
    pthread_t consumer_thread{};
    CHECK_EQ(pthread_create(&consumer_thread, nullptr, close_drain_consumer_entry, &ctx), 0);

    while (!ctx.started.load(std::memory_order_acquire)) {
        usleep(1000);
    }
    usleep(15000);  // Let consumer drain and block on empty buffer.

    buf.close();
    CHECK_EQ(buf.push(44), buffer_bridge::PushStatus::CLOSED);
    CHECK_EQ(pthread_join(consumer_thread, nullptr), 0);

    CHECK_EQ(ctx.popped.size(), static_cast<std::size_t>(3));
    CHECK_EQ(ctx.popped[0], 11);
    CHECK_EQ(ctx.popped[1], 22);
    CHECK_EQ(ctx.popped[2], 33);
    CHECK(buf.snapshot().consumer_waits >= static_cast<std::uint64_t>(1));
}

struct BlockedWaiterContext {
    buffer_bridge::BoundedBuffer<int>* buffer = nullptr;
    std::atomic<bool> done{false};
    buffer_bridge::PushStatus push_result = buffer_bridge::PushStatus::OK;
    bool pop_result = true;
};

extern "C" void* blocked_producer_entry(void* arg) {
    auto* ctx = static_cast<BlockedWaiterContext*>(arg);
    ctx->push_result = ctx->buffer->push(999);
    ctx->done.store(true, std::memory_order_release);
    return nullptr;
}

extern "C" void* blocked_consumer_entry(void* arg) {
    auto* ctx = static_cast<BlockedWaiterContext*>(arg);
    int out = 0;
    ctx->pop_result = ctx->buffer->pop(out);
    ctx->done.store(true, std::memory_order_release);
    return nullptr;
}

void test_shutdown_abort_wakes_blocked_producer_and_consumer() {
    // 1. Producer blocked on full buffer.
    {
        buffer_bridge::BoundedBuffer<int> full_buf(2, buffer_bridge::OverflowPolicy::BLOCK);
        CHECK_EQ(full_buf.push(1), buffer_bridge::PushStatus::OK);
        CHECK_EQ(full_buf.push(2), buffer_bridge::PushStatus::OK);

        BlockedWaiterContext ctx;
        ctx.buffer = &full_buf;
        pthread_t producer_thread{};
        CHECK_EQ(pthread_create(&producer_thread, nullptr, blocked_producer_entry, &ctx), 0);

        while (full_buf.snapshot().producer_waits == 0) {
            usleep(1000);
        }
        CHECK(!ctx.done.load(std::memory_order_acquire));

        full_buf.shutdown(false);
        CHECK_EQ(pthread_join(producer_thread, nullptr), 0);
        CHECK(ctx.done.load(std::memory_order_acquire));
        CHECK_EQ(ctx.push_result, buffer_bridge::PushStatus::CLOSED);
    }

    // 2. Consumer blocked on empty buffer.
    {
        buffer_bridge::BoundedBuffer<int> empty_buf(2, buffer_bridge::OverflowPolicy::BLOCK);
        BlockedWaiterContext ctx;
        ctx.buffer = &empty_buf;
        pthread_t consumer_thread{};
        CHECK_EQ(pthread_create(&consumer_thread, nullptr, blocked_consumer_entry, &ctx), 0);

        while (empty_buf.snapshot().consumer_waits == 0) {
            usleep(1000);
        }
        CHECK(!ctx.done.load(std::memory_order_acquire));

        empty_buf.shutdown(false);
        CHECK_EQ(pthread_join(consumer_thread, nullptr), 0);
        CHECK(ctx.done.load(std::memory_order_acquire));
        CHECK(!ctx.pop_result);
    }
}

void test_metrics_percentiles_and_exports() {
    buffer_bridge::MetricsCollector metrics;
    metrics.mark_start();
    for (int i = 1; i <= 100; ++i) {
        metrics.record_produced();
        metrics.record_consumed();
        metrics.record_latency_us(static_cast<double>(i));
    }
    metrics.mark_stop();

    const auto snap = metrics.snapshot();
    CHECK_EQ(snap.produced, static_cast<std::uint64_t>(100));
    CHECK_EQ(snap.consumed, static_cast<std::uint64_t>(100));
    CHECK(std::fabs(snap.min_latency_us - 1.0) < 1e-6);
    CHECK(std::fabs(snap.max_latency_us - 100.0) < 1e-6);
    CHECK(std::fabs(snap.avg_latency_us - 50.5) < 1e-6);
    CHECK(std::fabs(snap.p95_latency_us - 95.0) < 1e-6);
    CHECK(std::fabs(snap.p99_latency_us - 99.0) < 1e-6);

    const std::string json_path = "/tmp/buffer_bridge_unit_test_metrics.json";
    const std::string csv_path = "/tmp/buffer_bridge_unit_test_metrics.csv";
    buffer_bridge::RunMetadata meta;
    meta.producers = 2;
    meta.consumers = 2;
    meta.capacity = 8;
    meta.items_requested = 100;
    meta.policy = "block";

    std::string err;
    CHECK(buffer_bridge::MetricsCollector::export_json(json_path, snap, meta, err));
    CHECK(buffer_bridge::MetricsCollector::export_csv(csv_path, snap, meta, err));

    std::ifstream json_in(json_path);
    std::string json_content((std::istreambuf_iterator<char>(json_in)), std::istreambuf_iterator<char>());
    CHECK(json_content.find("\"p99\": 99.000") != std::string::npos);

    std::ifstream csv_in(csv_path);
    std::string csv_header;
    std::string csv_row;
    CHECK(static_cast<bool>(std::getline(csv_in, csv_header)));
    CHECK(static_cast<bool>(std::getline(csv_in, csv_row)));
    CHECK(csv_header.find("latency_p99_us") != std::string::npos);
    CHECK(!csv_row.empty());

    std::remove(json_path.c_str());
    std::remove(csv_path.c_str());
}

void test_cli_parser() {
    // Valid arguments including --flag=value form.
    {
        char arg0[] = "buffer-bridge";
        char arg1[] = "--producers";
        char arg2[] = "8";
        char arg3[] = "--consumers=4";
        char arg4[] = "--capacity";
        char arg5[] = "64";
        char arg6[] = "--items=50000";
        char arg7[] = "--policy";
        char arg8[] = "drop-oldest";
        char arg9[] = "--log-level=quiet";
        char arg10[] = "--benchmark";
        char* argv[] = {arg0, arg1, arg2, arg3, arg4, arg5, arg6, arg7, arg8, arg9, arg10};

        buffer_bridge::CliOptions opts;
        std::string err;
        const auto status = buffer_bridge::CliParser::parse(11, argv, opts, err);
        CHECK_EQ(status, buffer_bridge::ParseStatus::OK);
        CHECK_EQ(opts.producers, static_cast<std::size_t>(8));
        CHECK_EQ(opts.consumers, static_cast<std::size_t>(4));
        CHECK_EQ(opts.capacity, static_cast<std::size_t>(64));
        CHECK_EQ(opts.items, static_cast<std::uint64_t>(50000));
        CHECK(opts.items_specified);
        CHECK_EQ(opts.policy, buffer_bridge::OverflowPolicy::DROP_OLDEST);
        CHECK_EQ(opts.log_level, buffer_bridge::LogLevel::QUIET);
        CHECK(opts.benchmark_mode);
    }

    // Invalid negative value rejected.
    {
        char arg0[] = "buffer-bridge";
        char arg1[] = "--producers";
        char arg2[] = "-3";
        char* argv[] = {arg0, arg1, arg2};
        buffer_bridge::CliOptions opts;
        std::string err;
        CHECK_EQ(buffer_bridge::CliParser::parse(3, argv, opts, err), buffer_bridge::ParseStatus::ERROR);
    }

    // Invalid trailing junk rejected.
    {
        char arg0[] = "buffer-bridge";
        char arg1[] = "--capacity";
        char arg2[] = "16abc";
        char* argv[] = {arg0, arg1, arg2};
        buffer_bridge::CliOptions opts;
        std::string err;
        CHECK_EQ(buffer_bridge::CliParser::parse(3, argv, opts, err), buffer_bridge::ParseStatus::ERROR);
    }

    // Unknown flag rejected.
    {
        char arg0[] = "buffer-bridge";
        char arg1[] = "--does-not-exist";
        char* argv[] = {arg0, arg1};
        buffer_bridge::CliOptions opts;
        std::string err;
        CHECK_EQ(buffer_bridge::CliParser::parse(2, argv, opts, err), buffer_bridge::ParseStatus::ERROR);
    }

    // --help returns HELP status.
    {
        char arg0[] = "buffer-bridge";
        char arg1[] = "--help";
        char* argv[] = {arg0, arg1};
        buffer_bridge::CliOptions opts;
        std::string err;
        CHECK_EQ(buffer_bridge::CliParser::parse(2, argv, opts, err), buffer_bridge::ParseStatus::HELP);
    }
}

}  // namespace

int main() {
    std::cout << "=== buffer-bridge unit tests ===\n";
    run_test("zero_capacity_throws", test_zero_capacity_throws);
    run_test("fifo_ordering", test_fifo_ordering);
    run_test("wrap_around_indexing", test_wrap_around_indexing);
    run_test("drop_oldest_policy", test_drop_oldest_policy);
    run_test("move_only_items", test_move_only_items);
    run_test("close_drains_and_wakes_consumer", test_close_drains_and_wakes_consumer);
    run_test("shutdown_abort_wakes_blocked_producer_and_consumer",
             test_shutdown_abort_wakes_blocked_producer_and_consumer);
    run_test("metrics_percentiles_and_exports", test_metrics_percentiles_and_exports);
    run_test("cli_parser", test_cli_parser);

    std::cout << "\nSummary: " << (g_tests_run - g_tests_failed) << "/" << g_tests_run << " passed.\n";
    return (g_tests_failed == 0) ? 0 : 1;
}
