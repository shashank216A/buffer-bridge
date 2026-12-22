#include "buffer_bridge/cli_parser.hpp"
#include "buffer_bridge/logger.hpp"
#include "buffer_bridge/metrics.hpp"
#include "buffer_bridge/thread_pool.hpp"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

volatile sig_atomic_t g_signal_count = 0;

/**
 * @brief Async-signal-safe handler for SIGINT and SIGTERM.
 *
 * Intentionally does NOT call pthread_cond_broadcast(), malloc(), or stdio.
 * The main monitor loop polls g_signal_count and performs clean shutdown wakeup.
 */
extern "C" void buffer_bridge_signal_handler(int /*signum*/) {
    if (g_signal_count < 2) {
        g_signal_count = g_signal_count + 1;
    }
}

void install_signal_handlers() {
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_handler = buffer_bridge_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;  // Do NOT set SA_RESTART so monitor sleep wakes immediately.
    (void)sigaction(SIGINT, &sa, nullptr);
    (void)sigaction(SIGTERM, &sa, nullptr);
}

void sleep_ms_interruptible(long ms) {
    struct timespec req {};
    req.tv_sec = ms / 1000L;
    req.tv_nsec = (ms % 1000L) * 1000000L;
    (void)nanosleep(&req, nullptr);
}

std::string format_uint_commas(std::uint64_t value) {
    std::string digits = std::to_string(value);
    std::string out;
    out.reserve(digits.size() + digits.size() / 3);
    const std::size_t n = digits.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (i > 0 && (n - i) % 3 == 0) {
            out.push_back(',');
        }
        out.push_back(digits[i]);
    }
    return out;
}

std::string make_occupancy_bar(std::size_t current, std::size_t capacity, std::size_t width) {
    if (capacity == 0 || width == 0) {
        return "";
    }
    const std::size_t clamped = std::min(current, capacity);
    const std::size_t filled = (clamped * width) / capacity;
    std::string bar;
    bar.reserve(width * 3 + 2);
    bar.push_back('[');
    for (std::size_t i = 0; i < width; ++i) {
        bar += (i < filled) ? "\xE2\x96\x88" : "\xE2\x96\x91";  // UTF-8 '█' / '░'
    }
    bar.push_back(']');
    return bar;
}

void print_dashboard_line(const buffer_bridge::BufferSnapshot& buf_snap,
                          std::size_t active_producers,
                          std::size_t active_consumers,
                          double rolling_rate) {
    const double pct = (buf_snap.capacity > 0)
                           ? (100.0 * static_cast<double>(buf_snap.size) /
                              static_cast<double>(buf_snap.capacity))
                           : 0.0;
    const std::string bar = make_occupancy_bar(buf_snap.size, buf_snap.capacity, 16);

    std::fprintf(stdout,
                 "\r%s %zu/%zu (%3.0f%%) | P:%zu C:%zu | In:%s Out:%s Drop:%s | %s items/s\033[K",
                 bar.c_str(),
                 buf_snap.size,
                 buf_snap.capacity,
                 pct,
                 active_producers,
                 active_consumers,
                 format_uint_commas(buf_snap.total_pushed).c_str(),
                 format_uint_commas(buf_snap.total_popped).c_str(),
                 format_uint_commas(buf_snap.total_dropped).c_str(),
                 format_uint_commas(static_cast<std::uint64_t>(rolling_rate)).c_str());
    std::fflush(stdout);
}

void clear_dashboard_line() {
    std::fprintf(stdout, "\r\033[K");
    std::fflush(stdout);
}

void print_summary_report(const buffer_bridge::RunMetadata& meta,
                          const buffer_bridge::MetricsSnapshot& snap) {
    const std::uint64_t accounted = snap.consumed + snap.dropped + snap.current_occupancy;
    const bool invariant_ok = (snap.produced == accounted);

    std::cout << "\n==================== buffer-bridge summary ====================\n";
    std::cout << "  Config          : " << meta.producers << "P x " << meta.consumers
              << "C | cap=" << meta.capacity
              << " | policy=" << meta.policy
              << " | items=" << format_uint_commas(meta.items_requested) << "\n";
    std::cout << "  Status          : "
              << (meta.interrupted ? (meta.drained ? "INTERRUPTED (drained)" : "ABORTED")
                                   : "COMPLETED")
              << "\n";
    std::cout << "  Produced        : " << format_uint_commas(snap.produced) << "\n";
    std::cout << "  Consumed        : " << format_uint_commas(snap.consumed) << "\n";
    std::cout << "  Dropped         : " << format_uint_commas(snap.dropped) << "\n";
    std::cout << "  Residual        : " << snap.current_occupancy << "\n";
    std::cout << "  Invariant Check : " << (invariant_ok ? "PASS" : "FAIL")
              << " (produced == consumed + dropped + residual)\n";
    std::cout << "  Peak Occupancy  : " << snap.peak_occupancy << "/" << snap.capacity << "\n";
    std::cout << "  Waits (P / C)   : " << format_uint_commas(snap.producer_waits)
              << " / " << format_uint_commas(snap.consumer_waits)
              << " (total: " << format_uint_commas(snap.wait_count) << ")\n";
    std::cout << std::fixed << std::setprecision(4);
    std::cout << "  Elapsed         : " << snap.elapsed_seconds << " s\n";
    std::cout << std::setprecision(0);
    std::cout << "  Throughput      : "
              << format_uint_commas(static_cast<std::uint64_t>(snap.throughput_items_per_sec))
              << " items/s\n";
    std::cout << std::setprecision(2);
    std::cout << "  Latency (us)    : min=" << snap.min_latency_us
              << " | avg=" << snap.avg_latency_us
              << " | p95=" << snap.p95_latency_us
              << " | p99=" << snap.p99_latency_us
              << " | max=" << snap.max_latency_us;
    if (snap.latency_sampled) {
        std::cout << "  [reservoir: " << snap.latency_samples << "/" << snap.latency_count << "]";
    }
    std::cout << "\n";
    std::cout << "===============================================================\n";
}

int run_benchmark_matrix(const buffer_bridge::CliOptions& opts, buffer_bridge::Logger& logger) {
    const std::vector<std::size_t> capacities = {4, 16, 64, 256};
    const std::vector<std::pair<std::size_t, std::size_t>> thread_configs = {
        {1, 1}, {2, 2}, {4, 4}, {8, 8}
    };
    const std::uint64_t items_per_run = opts.items_specified ? opts.items : 50000ULL;

    const buffer_bridge::LogLevel saved_level = logger.level();
    logger.set_level(buffer_bridge::LogLevel::QUIET);

    std::cout << "Running buffer-bridge benchmark matrix ("
              << format_uint_commas(items_per_run) << " items/run, policy="
              << buffer_bridge::overflow_policy_to_string(opts.policy) << ")...\n\n";

    std::cout << "| Threads | Capacity | Policy      | Produced | Consumed | Dropped | Throughput (items/s) | Avg (us) | P95 (us) | P99 (us) | Waits |\n";
    std::cout << "|--------:|---------:|:------------|---------:|---------:|--------:|---------------------:|---------:|---------:|---------:|------:|\n";

    std::vector<std::pair<buffer_bridge::RunMetadata, buffer_bridge::MetricsSnapshot>> results;
    results.reserve(capacities.size() * thread_configs.size());

    bool interrupted = false;

    for (const auto& tc : thread_configs) {
        for (const std::size_t cap : capacities) {
            if (g_signal_count > 0) {
                interrupted = true;
                break;
            }

            buffer_bridge::EngineConfig cfg;
            cfg.producers = tc.first;
            cfg.consumers = tc.second;
            cfg.capacity = cap;
            cfg.total_items = items_per_run;
            cfg.policy = opts.policy;
            cfg.producer_delay_ms = opts.producer_delay_ms;
            cfg.consumer_delay_ms = opts.consumer_delay_ms;

            buffer_bridge::ThreadEngine engine(cfg, logger);
            engine.start();

            bool stop_sent = false;
            bool abort_sent = false;
            while (engine.is_running()) {
                if (g_signal_count >= 1 && !stop_sent) {
                    engine.request_stop(true);
                    stop_sent = true;
                    interrupted = true;
                }
                if (g_signal_count >= 2 && !abort_sent) {
                    engine.request_stop(false);
                    abort_sent = true;
                }
                sleep_ms_interruptible(20);
            }
            engine.join();

            const auto errs = engine.errors();
            if (!errs.empty()) {
                logger.set_level(saved_level);
                for (const auto& e : errs) {
                    std::cerr << "Benchmark error: " << e << "\n";
                }
                return 1;
            }

            buffer_bridge::RunMetadata meta;
            meta.producers = cfg.producers;
            meta.consumers = cfg.consumers;
            meta.capacity = cfg.capacity;
            meta.items_requested = cfg.total_items;
            meta.policy = buffer_bridge::overflow_policy_to_string(cfg.policy);
            meta.producer_delay_ms = cfg.producer_delay_ms;
            meta.consumer_delay_ms = cfg.consumer_delay_ms;
            meta.interrupted = engine.was_stopped();
            meta.drained = !engine.was_aborted();

            const buffer_bridge::MetricsSnapshot snap = engine.snapshot();
            results.emplace_back(meta, snap);

            const std::string thread_label = std::to_string(tc.first) + "x" + std::to_string(tc.second);
            std::cout << "| " << std::setw(7) << thread_label
                      << " | " << std::setw(8) << cap
                      << " | " << std::setw(11) << std::left << meta.policy << std::right
                      << " | " << std::setw(8) << snap.produced
                      << " | " << std::setw(8) << snap.consumed
                      << " | " << std::setw(7) << snap.dropped
                      << " | " << std::setw(20) << std::fixed << std::setprecision(0)
                      << snap.throughput_items_per_sec
                      << " | " << std::setw(8) << std::setprecision(2) << snap.avg_latency_us
                      << " | " << std::setw(8) << std::setprecision(2) << snap.p95_latency_us
                      << " | " << std::setw(8) << std::setprecision(2) << snap.p99_latency_us
                      << " | " << std::setw(5) << snap.wait_count
                      << " |\n";
        }
        if (interrupted) {
            break;
        }
    }

    logger.set_level(saved_level);

    if (interrupted) {
        std::cout << "\nBenchmark matrix interrupted by signal; partial results reported.\n";
    }

    std::string export_error;
    if (!opts.export_json_path.empty()) {
        if (!buffer_bridge::MetricsCollector::export_benchmark_json(opts.export_json_path, results, export_error)) {
            std::cerr << "Error: " << export_error << "\n";
            return 1;
        }
        std::cout << "\nExported benchmark JSON to " << opts.export_json_path << "\n";
    }
    if (!opts.export_csv_path.empty()) {
        if (!buffer_bridge::MetricsCollector::export_benchmark_csv(opts.export_csv_path, results, export_error)) {
            std::cerr << "Error: " << export_error << "\n";
            return 1;
        }
        std::cout << "Exported benchmark CSV to " << opts.export_csv_path << "\n";
    }

    return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    install_signal_handlers();

    buffer_bridge::CliOptions opts;
    std::string parse_error;
    const buffer_bridge::ParseStatus status = buffer_bridge::CliParser::parse(argc, argv, opts, parse_error);

    if (status == buffer_bridge::ParseStatus::HELP) {
        std::cout << buffer_bridge::CliParser::usage(argc > 0 ? argv[0] : "buffer-bridge");
        return 0;
    }
    if (status == buffer_bridge::ParseStatus::ERROR) {
        std::cerr << "Argument error: " << parse_error << "\n";
        return 2;
    }

    buffer_bridge::Logger logger(opts.log_level, stderr);

    try {
        if (opts.benchmark_mode) {
            return run_benchmark_matrix(opts, logger);
        }

        buffer_bridge::EngineConfig cfg;
        cfg.producers = opts.producers;
        cfg.consumers = opts.consumers;
        cfg.capacity = opts.capacity;
        cfg.total_items = opts.items;
        cfg.policy = opts.policy;
        cfg.producer_delay_ms = opts.producer_delay_ms;
        cfg.consumer_delay_ms = opts.consumer_delay_ms;

        logger.info("main",
                    "Starting engine: " + std::to_string(cfg.producers) + "P x " +
                        std::to_string(cfg.consumers) + "C, capacity=" +
                        std::to_string(cfg.capacity) + ", items=" +
                        std::to_string(cfg.total_items) + ", policy=" +
                        buffer_bridge::overflow_policy_to_string(cfg.policy));

        const bool use_dashboard =
            !opts.no_dashboard &&
            opts.log_level != buffer_bridge::LogLevel::QUIET &&
            isatty(STDOUT_FILENO) == 1;

        buffer_bridge::ThreadEngine engine(cfg, logger);
        engine.start();

        bool stop_sent = false;
        bool abort_sent = false;
        std::uint64_t prev_popped = 0;
        auto prev_time = std::chrono::steady_clock::now();

        while (engine.is_running()) {
            const sig_atomic_t sig_count = g_signal_count;
            if (sig_count >= 1 && !stop_sent) {
                if (use_dashboard) {
                    clear_dashboard_line();
                }
                logger.warn("signal", "Shutdown requested; stopping producers and draining buffer (press Ctrl+C again to abort)");
                engine.request_stop(true);
                stop_sent = true;
            }
            if (sig_count >= 2 && !abort_sent) {
                if (use_dashboard) {
                    clear_dashboard_line();
                }
                logger.warn("signal", "Immediate abort requested; waking all blocked threads");
                engine.request_stop(false);
                abort_sent = true;
            }

            if (use_dashboard) {
                const auto now = std::chrono::steady_clock::now();
                const double dt = std::chrono::duration<double>(now - prev_time).count();
                const buffer_bridge::BufferSnapshot buf_snap = engine.buffer().snapshot();
                const double rolling_rate =
                    (dt > 0.0 && buf_snap.total_popped >= prev_popped)
                        ? (static_cast<double>(buf_snap.total_popped - prev_popped) / dt)
                        : 0.0;
                print_dashboard_line(buf_snap, engine.active_producers(), engine.active_consumers(), rolling_rate);
                prev_popped = buf_snap.total_popped;
                prev_time = now;
            }

            sleep_ms_interruptible(use_dashboard ? 80L : 25L);
        }

        engine.join();
        if (use_dashboard) {
            clear_dashboard_line();
        }

        const auto worker_errors = engine.errors();
        if (!worker_errors.empty()) {
            for (const auto& err : worker_errors) {
                logger.error("engine", err);
            }
            return 1;
        }

        buffer_bridge::RunMetadata meta;
        meta.producers = cfg.producers;
        meta.consumers = cfg.consumers;
        meta.capacity = cfg.capacity;
        meta.items_requested = cfg.total_items;
        meta.policy = buffer_bridge::overflow_policy_to_string(cfg.policy);
        meta.producer_delay_ms = cfg.producer_delay_ms;
        meta.consumer_delay_ms = cfg.consumer_delay_ms;
        meta.interrupted = engine.was_stopped();
        meta.drained = !engine.was_aborted();

        const buffer_bridge::MetricsSnapshot snap = engine.snapshot();

        if (opts.log_level != buffer_bridge::LogLevel::QUIET) {
            print_summary_report(meta, snap);
        }

        std::string export_error;
        if (!opts.export_json_path.empty()) {
            if (!buffer_bridge::MetricsCollector::export_json(opts.export_json_path, snap, meta, export_error)) {
                logger.error("export", export_error);
                return 1;
            }
            logger.info("export", "Wrote JSON metrics to " + opts.export_json_path);
        }
        if (!opts.export_csv_path.empty()) {
            if (!buffer_bridge::MetricsCollector::export_csv(opts.export_csv_path, snap, meta, export_error)) {
                logger.error("export", export_error);
                return 1;
            }
            logger.info("export", "Wrote CSV metrics to " + opts.export_csv_path);
        }

        return 0;
    } catch (const std::exception& ex) {
        logger.error("main", std::string("Fatal error: ") + ex.what());
        return 1;
    }
}
