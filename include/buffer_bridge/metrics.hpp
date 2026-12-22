#ifndef BUFFER_BRIDGE_METRICS_HPP
#define BUFFER_BRIDGE_METRICS_HPP

#include "buffer_bridge/bounded_buffer.hpp"
#include "buffer_bridge/pthread_raii.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace buffer_bridge {

/**
 * @brief Immutable metadata describing a benchmark or engine run for structured exports.
 */
struct RunMetadata {
    std::size_t producers = 0;
    std::size_t consumers = 0;
    std::size_t capacity = 0;
    std::uint64_t items_requested = 0;
    std::string policy = "block";
    std::uint32_t producer_delay_ms = 0;
    std::uint32_t consumer_delay_ms = 0;
    bool interrupted = false;
    bool drained = true;
};

/**
 * @brief Point-in-time consolidated telemetry report.
 */
struct MetricsSnapshot {
    std::uint64_t produced = 0;
    std::uint64_t consumed = 0;
    std::uint64_t dropped = 0;
    std::size_t current_occupancy = 0;
    std::size_t peak_occupancy = 0;
    std::size_t capacity = 0;
    std::uint64_t producer_waits = 0;
    std::uint64_t consumer_waits = 0;
    std::uint64_t wait_count = 0;
    double elapsed_seconds = 0.0;
    double produce_throughput = 0.0;
    double throughput_items_per_sec = 0.0;
    double min_latency_us = 0.0;
    double avg_latency_us = 0.0;
    double p95_latency_us = 0.0;
    double p99_latency_us = 0.0;
    double max_latency_us = 0.0;
    std::uint64_t latency_count = 0;
    std::size_t latency_samples = 0;
    bool latency_sampled = false;
};

/**
 * @brief Thread-safe collector for throughput, occupancy, wait counts, and latency percentiles.
 *
 * Stores exact enqueue-to-dequeue latency samples up to max_samples (default 1,000,000),
 * automatically transitioning to deterministic Algorithm R reservoir sampling beyond that cap
 * while keeping exact running min, sum/avg, and max across all items.
 */
class MetricsCollector {
public:
    static constexpr std::size_t kDefaultMaxSamples = 1000000U;

    explicit MetricsCollector(std::size_t max_samples = kDefaultMaxSamples);

    ~MetricsCollector() noexcept = default;

    MetricsCollector(const MetricsCollector&) = delete;
    MetricsCollector& operator=(const MetricsCollector&) = delete;
    MetricsCollector(MetricsCollector&&) = delete;
    MetricsCollector& operator=(MetricsCollector&&) = delete;

    void reset();
    void reserve_latency_samples(std::size_t expected_items);

    void mark_start();
    void mark_stop();
    double elapsed_seconds() const;

    void record_produced() noexcept;
    void record_consumed() noexcept;
    void record_dropped() noexcept;
    void record_wait() noexcept;
    void update_peak_occupancy(std::size_t occupancy) noexcept;

    /**
     * @brief Records one enqueue-to-dequeue item latency measurement in microseconds.
     */
    void record_latency_us(double latency_us);

    /**
     * @brief Builds a complete metrics snapshot.
     *
     * If @p buffer_snapshot is provided, occupancy, push/pop/drop, and wait counters are sourced
     * directly from the ring buffer so they strictly obey the conservation invariant.
     */
    MetricsSnapshot snapshot(const BufferSnapshot* buffer_snapshot = nullptr) const;

    static double compute_percentile(std::vector<double>& sorted_samples, double percentile);

    static bool export_json(const std::string& path,
                            const MetricsSnapshot& snap,
                            const RunMetadata& meta,
                            std::string& error_out);

    static bool export_csv(const std::string& path,
                           const MetricsSnapshot& snap,
                           const RunMetadata& meta,
                           std::string& error_out);

    static bool export_benchmark_json(const std::string& path,
                                      const std::vector<std::pair<RunMetadata, MetricsSnapshot>>& results,
                                      std::string& error_out);

    static bool export_benchmark_csv(const std::string& path,
                                     const std::vector<std::pair<RunMetadata, MetricsSnapshot>>& results,
                                     std::string& error_out);

private:
    const std::size_t max_samples_;

    std::atomic<std::uint64_t> produced_{0};
    std::atomic<std::uint64_t> consumed_{0};
    std::atomic<std::uint64_t> dropped_{0};
    std::atomic<std::uint64_t> wait_count_{0};
    std::atomic<std::size_t> peak_occupancy_{0};

    mutable PthreadMutex timing_mutex_;
    bool started_ = false;
    bool stopped_ = false;
    std::chrono::steady_clock::time_point start_time_{};
    std::chrono::steady_clock::time_point stop_time_{};

    mutable PthreadMutex latency_mutex_;
    std::vector<double> latencies_us_;
    std::uint64_t latency_count_ = 0;
    double sum_latency_us_ = 0.0;
    double min_latency_us_ = 0.0;
    double max_latency_us_ = 0.0;
    bool reservoir_active_ = false;
    std::mt19937_64 rng_{0xB0FFE2B21D6EULL};
};

}  // namespace buffer_bridge

#endif  // BUFFER_BRIDGE_METRICS_HPP
