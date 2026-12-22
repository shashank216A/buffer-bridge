#include "buffer_bridge/metrics.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace buffer_bridge {

namespace {

double safe_finite(double value) noexcept {
    return std::isfinite(value) ? value : 0.0;
}

std::string json_escape(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char ch : input) {
        switch (ch) {
            case '\"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (ch < 0x20U) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

std::string csv_escape(const std::string& input) {
    bool needs_quotes = false;
    for (char ch : input) {
        if (ch == ',' || ch == '"' || ch == '\n' || ch == '\r') {
            needs_quotes = true;
            break;
        }
    }
    if (!needs_quotes) {
        return input;
    }

    std::string out;
    out.reserve(input.size() + 4);
    out.push_back('"');
    for (char ch : input) {
        if (ch == '"') {
            out += "\"\"";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('"');
    return out;
}

void write_json_entry(std::ostream& os,
                      const RunMetadata& meta,
                      const MetricsSnapshot& snap,
                      const std::string& indent) {
    os << std::fixed << std::setprecision(3);
    os << indent << "{\n";
    os << indent << "  \"config\": {\n";
    os << indent << "    \"producers\": " << meta.producers << ",\n";
    os << indent << "    \"consumers\": " << meta.consumers << ",\n";
    os << indent << "    \"capacity\": " << meta.capacity << ",\n";
    os << indent << "    \"items_requested\": " << meta.items_requested << ",\n";
    os << indent << "    \"policy\": \"" << json_escape(meta.policy) << "\",\n";
    os << indent << "    \"producer_delay_ms\": " << meta.producer_delay_ms << ",\n";
    os << indent << "    \"consumer_delay_ms\": " << meta.consumer_delay_ms << ",\n";
    os << indent << "    \"interrupted\": " << (meta.interrupted ? "true" : "false") << ",\n";
    os << indent << "    \"drained\": " << (meta.drained ? "true" : "false") << "\n";
    os << indent << "  },\n";
    os << indent << "  \"metrics\": {\n";
    os << indent << "    \"produced\": " << snap.produced << ",\n";
    os << indent << "    \"consumed\": " << snap.consumed << ",\n";
    os << indent << "    \"dropped\": " << snap.dropped << ",\n";
    os << indent << "    \"current_occupancy\": " << snap.current_occupancy << ",\n";
    os << indent << "    \"peak_occupancy\": " << snap.peak_occupancy << ",\n";
    os << indent << "    \"capacity\": " << snap.capacity << ",\n";
    os << indent << "    \"producer_waits\": " << snap.producer_waits << ",\n";
    os << indent << "    \"consumer_waits\": " << snap.consumer_waits << ",\n";
    os << indent << "    \"wait_count\": " << snap.wait_count << ",\n";
    os << indent << "    \"elapsed_seconds\": " << std::setprecision(6) << safe_finite(snap.elapsed_seconds) << ",\n";
    os << indent << "    \"produce_throughput_items_per_sec\": " << std::setprecision(2)
       << safe_finite(snap.produce_throughput) << ",\n";
    os << indent << "    \"throughput_items_per_sec\": " << std::setprecision(2)
       << safe_finite(snap.throughput_items_per_sec) << ",\n";
    os << indent << "    \"latency_us\": {\n";
    os << indent << "      \"min\": " << std::setprecision(3) << safe_finite(snap.min_latency_us) << ",\n";
    os << indent << "      \"avg\": " << std::setprecision(3) << safe_finite(snap.avg_latency_us) << ",\n";
    os << indent << "      \"p95\": " << std::setprecision(3) << safe_finite(snap.p95_latency_us) << ",\n";
    os << indent << "      \"p99\": " << std::setprecision(3) << safe_finite(snap.p99_latency_us) << ",\n";
    os << indent << "      \"max\": " << std::setprecision(3) << safe_finite(snap.max_latency_us) << ",\n";
    os << indent << "      \"count\": " << snap.latency_count << ",\n";
    os << indent << "      \"samples_retained\": " << snap.latency_samples << ",\n";
    os << indent << "      \"reservoir_sampled\": " << (snap.latency_sampled ? "true" : "false") << "\n";
    os << indent << "    }\n";
    os << indent << "  }\n";
    os << indent << "}";
}

const char* kCsvHeader =
    "producers,consumers,capacity,items_requested,policy,producer_delay_ms,consumer_delay_ms,"
    "interrupted,drained,produced,consumed,dropped,current_occupancy,peak_occupancy,"
    "producer_waits,consumer_waits,wait_count,elapsed_seconds,produce_throughput_ips,"
    "throughput_ips,latency_min_us,latency_avg_us,latency_p95_us,latency_p99_us,latency_max_us,"
    "latency_count,latency_samples_retained,latency_sampled\n";

void write_csv_row(std::ostream& os, const RunMetadata& meta, const MetricsSnapshot& snap) {
    os << std::fixed;
    os << meta.producers << ','
       << meta.consumers << ','
       << meta.capacity << ','
       << meta.items_requested << ','
       << csv_escape(meta.policy) << ','
       << meta.producer_delay_ms << ','
       << meta.consumer_delay_ms << ','
       << (meta.interrupted ? 1 : 0) << ','
       << (meta.drained ? 1 : 0) << ','
       << snap.produced << ','
       << snap.consumed << ','
       << snap.dropped << ','
       << snap.current_occupancy << ','
       << snap.peak_occupancy << ','
       << snap.producer_waits << ','
       << snap.consumer_waits << ','
       << snap.wait_count << ','
       << std::setprecision(6) << safe_finite(snap.elapsed_seconds) << ','
       << std::setprecision(2) << safe_finite(snap.produce_throughput) << ','
       << std::setprecision(2) << safe_finite(snap.throughput_items_per_sec) << ','
       << std::setprecision(3) << safe_finite(snap.min_latency_us) << ','
       << std::setprecision(3) << safe_finite(snap.avg_latency_us) << ','
       << std::setprecision(3) << safe_finite(snap.p95_latency_us) << ','
       << std::setprecision(3) << safe_finite(snap.p99_latency_us) << ','
       << std::setprecision(3) << safe_finite(snap.max_latency_us) << ','
       << snap.latency_count << ','
       << snap.latency_samples << ','
       << (snap.latency_sampled ? 1 : 0) << '\n';
}

}  // namespace

MetricsCollector::MetricsCollector(std::size_t max_samples)
    : max_samples_(max_samples) {}

void MetricsCollector::reset() {
    produced_.store(0, std::memory_order_relaxed);
    consumed_.store(0, std::memory_order_relaxed);
    dropped_.store(0, std::memory_order_relaxed);
    wait_count_.store(0, std::memory_order_relaxed);
    peak_occupancy_.store(0, std::memory_order_relaxed);

    {
        MutexGuard lock(timing_mutex_);
        started_ = false;
        stopped_ = false;
        start_time_ = {};
        stop_time_ = {};
    }

    {
        MutexGuard lock(latency_mutex_);
        latencies_us_.clear();
        latency_count_ = 0;
        sum_latency_us_ = 0.0;
        min_latency_us_ = 0.0;
        max_latency_us_ = 0.0;
        reservoir_active_ = false;
        rng_.seed(0xB0FFE2B21D6EULL);
    }
}

void MetricsCollector::reserve_latency_samples(std::size_t expected_items) {
    const std::size_t to_reserve = std::min(expected_items, max_samples_);
    MutexGuard lock(latency_mutex_);
    if (to_reserve > latencies_us_.capacity()) {
        latencies_us_.reserve(to_reserve);
    }
}

void MetricsCollector::mark_start() {
    MutexGuard lock(timing_mutex_);
    started_ = true;
    stopped_ = false;
    start_time_ = std::chrono::steady_clock::now();
    stop_time_ = start_time_;
}

void MetricsCollector::mark_stop() {
    MutexGuard lock(timing_mutex_);
    if (started_ && !stopped_) {
        stop_time_ = std::chrono::steady_clock::now();
        stopped_ = true;
    }
}

double MetricsCollector::elapsed_seconds() const {
    MutexGuard lock(timing_mutex_);
    if (!started_) {
        return 0.0;
    }
    const auto end = stopped_ ? stop_time_ : std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end - start_time_).count();
    return seconds > 0.0 ? seconds : 0.0;
}

void MetricsCollector::record_produced() noexcept {
    produced_.fetch_add(1, std::memory_order_relaxed);
}

void MetricsCollector::record_consumed() noexcept {
    consumed_.fetch_add(1, std::memory_order_relaxed);
}

void MetricsCollector::record_dropped() noexcept {
    dropped_.fetch_add(1, std::memory_order_relaxed);
}

void MetricsCollector::record_wait() noexcept {
    wait_count_.fetch_add(1, std::memory_order_relaxed);
}

void MetricsCollector::update_peak_occupancy(std::size_t occupancy) noexcept {
    std::size_t observed = peak_occupancy_.load(std::memory_order_relaxed);
    while (occupancy > observed &&
           !peak_occupancy_.compare_exchange_weak(observed, occupancy, std::memory_order_relaxed)) {
    }
}

void MetricsCollector::record_latency_us(double latency_us) {
    if (!std::isfinite(latency_us) || latency_us < 0.0) {
        latency_us = 0.0;
    }

    MutexGuard lock(latency_mutex_);
    if (latency_count_ == 0) {
        min_latency_us_ = latency_us;
        max_latency_us_ = latency_us;
    } else {
        if (latency_us < min_latency_us_) {
            min_latency_us_ = latency_us;
        }
        if (latency_us > max_latency_us_) {
            max_latency_us_ = latency_us;
        }
    }

    sum_latency_us_ += latency_us;
    const std::uint64_t n = ++latency_count_;

    if (max_samples_ == 0) {
        reservoir_active_ = true;
        return;
    }

    if (latencies_us_.size() < max_samples_) {
        latencies_us_.push_back(latency_us);
    } else {
        reservoir_active_ = true;
        std::uniform_int_distribution<std::uint64_t> dist(0, n - 1);
        const std::uint64_t slot = dist(rng_);
        if (slot < max_samples_) {
            latencies_us_[static_cast<std::size_t>(slot)] = latency_us;
        }
    }
}

double MetricsCollector::compute_percentile(std::vector<double>& sorted_samples, double percentile) {
    if (sorted_samples.empty()) {
        return 0.0;
    }
    if (percentile <= 0.0) {
        return sorted_samples.front();
    }
    if (percentile >= 100.0) {
        return sorted_samples.back();
    }

    const double rank = std::ceil((percentile / 100.0) * static_cast<double>(sorted_samples.size()));
    std::size_t index = (rank >= 1.0) ? static_cast<std::size_t>(rank) - 1 : 0;
    if (index >= sorted_samples.size()) {
        index = sorted_samples.size() - 1;
    }
    return sorted_samples[index];
}

MetricsSnapshot MetricsCollector::snapshot(const BufferSnapshot* buffer_snapshot) const {
    MetricsSnapshot snap;

    if (buffer_snapshot != nullptr) {
        snap.produced = buffer_snapshot->total_pushed;
        snap.consumed = buffer_snapshot->total_popped;
        snap.dropped = buffer_snapshot->total_dropped;
        snap.current_occupancy = buffer_snapshot->size;
        snap.peak_occupancy = buffer_snapshot->peak_size;
        snap.capacity = buffer_snapshot->capacity;
        snap.producer_waits = buffer_snapshot->producer_waits;
        snap.consumer_waits = buffer_snapshot->consumer_waits;
        snap.wait_count = buffer_snapshot->producer_waits + buffer_snapshot->consumer_waits;
    } else {
        snap.produced = produced_.load(std::memory_order_relaxed);
        snap.consumed = consumed_.load(std::memory_order_relaxed);
        snap.dropped = dropped_.load(std::memory_order_relaxed);
        snap.peak_occupancy = peak_occupancy_.load(std::memory_order_relaxed);
        snap.wait_count = wait_count_.load(std::memory_order_relaxed);
    }

    snap.elapsed_seconds = elapsed_seconds();
    if (snap.elapsed_seconds > 0.0) {
        snap.produce_throughput = static_cast<double>(snap.produced) / snap.elapsed_seconds;
        snap.throughput_items_per_sec = static_cast<double>(snap.consumed) / snap.elapsed_seconds;
    }

    std::vector<double> samples_copy;
    {
        MutexGuard lock(latency_mutex_);
        snap.latency_count = latency_count_;
        snap.latency_sampled = reservoir_active_;
        if (latency_count_ > 0) {
            snap.min_latency_us = min_latency_us_;
            snap.max_latency_us = max_latency_us_;
            snap.avg_latency_us = sum_latency_us_ / static_cast<double>(latency_count_);
            samples_copy = latencies_us_;
        }
    }

    snap.latency_samples = samples_copy.size();
    if (!samples_copy.empty()) {
        std::sort(samples_copy.begin(), samples_copy.end());
        snap.p95_latency_us = compute_percentile(samples_copy, 95.0);
        snap.p99_latency_us = compute_percentile(samples_copy, 99.0);
    }

    return snap;
}

bool MetricsCollector::export_json(const std::string& path,
                                   const MetricsSnapshot& snap,
                                   const RunMetadata& meta,
                                   std::string& error_out) {
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        error_out = "Failed to open JSON export path for writing: " + path;
        return false;
    }
    write_json_entry(out, meta, snap, "");
    out << '\n';
    out.flush();
    if (!out.good()) {
        error_out = "Failed while writing JSON export file: " + path;
        return false;
    }
    return true;
}

bool MetricsCollector::export_csv(const std::string& path,
                                  const MetricsSnapshot& snap,
                                  const RunMetadata& meta,
                                  std::string& error_out) {
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        error_out = "Failed to open CSV export path for writing: " + path;
        return false;
    }
    out << kCsvHeader;
    write_csv_row(out, meta, snap);
    out.flush();
    if (!out.good()) {
        error_out = "Failed while writing CSV export file: " + path;
        return false;
    }
    return true;
}

bool MetricsCollector::export_benchmark_json(
    const std::string& path,
    const std::vector<std::pair<RunMetadata, MetricsSnapshot>>& results,
    std::string& error_out) {
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        error_out = "Failed to open benchmark JSON export path for writing: " + path;
        return false;
    }

    out << "{\n  \"benchmark_runs\": [\n";
    for (std::size_t i = 0; i < results.size(); ++i) {
        write_json_entry(out, results[i].first, results[i].second, "    ");
        if (i + 1 < results.size()) {
            out << ',';
        }
        out << '\n';
    }
    out << "  ]\n}\n";
    out.flush();
    if (!out.good()) {
        error_out = "Failed while writing benchmark JSON export file: " + path;
        return false;
    }
    return true;
}

bool MetricsCollector::export_benchmark_csv(
    const std::string& path,
    const std::vector<std::pair<RunMetadata, MetricsSnapshot>>& results,
    std::string& error_out) {
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        error_out = "Failed to open benchmark CSV export path for writing: " + path;
        return false;
    }

    out << kCsvHeader;
    for (const auto& entry : results) {
        write_csv_row(out, entry.first, entry.second);
    }
    out.flush();
    if (!out.good()) {
        error_out = "Failed while writing benchmark CSV export file: " + path;
        return false;
    }
    return true;
}

}  // namespace buffer_bridge
