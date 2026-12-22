#ifndef BUFFER_BRIDGE_THREAD_POOL_HPP
#define BUFFER_BRIDGE_THREAD_POOL_HPP

#include "buffer_bridge/bounded_buffer.hpp"
#include "buffer_bridge/logger.hpp"
#include "buffer_bridge/metrics.hpp"
#include "buffer_bridge/pthread_raii.hpp"

#include <pthread.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace buffer_bridge {

/**
 * @brief Payload item transferred from producers to consumers through BoundedBuffer.
 */
struct WorkItem {
    std::uint64_t sequence_id = 0;
    std::uint32_t producer_id = 0;
    std::uint64_t payload = 0;
    std::chrono::steady_clock::time_point enqueued_at{};
};

/**
 * @brief Execution parameters for ThreadEngine.
 */
struct EngineConfig {
    std::size_t producers = 4;
    std::size_t consumers = 4;
    std::size_t capacity = 16;
    std::uint64_t total_items = 1000;
    OverflowPolicy policy = OverflowPolicy::BLOCK;
    std::uint32_t producer_delay_ms = 0;
    std::uint32_t consumer_delay_ms = 0;
};

/**
 * @brief Orchestrates POSIX producer and consumer worker threads over a BoundedBuffer<WorkItem>.
 *
 * Resource & safety guarantees:
 * - Strict RAII: destructor requests stop and joins every started pthread.
 * - Rollback on partial pthread_create failure so no thread leaks.
 * - Exceptions thrown inside worker bodies are caught before crossing the pthread C boundary;
 *   any fatal error is recorded and wakes peer threads via shutdown(false).
 * - The last producer to exit closes the ring buffer so consumers drain and terminate cleanly.
 */
class ThreadEngine {
public:
    ThreadEngine(const EngineConfig& config, Logger& logger);
    ~ThreadEngine() noexcept;

    ThreadEngine(const ThreadEngine&) = delete;
    ThreadEngine& operator=(const ThreadEngine&) = delete;
    ThreadEngine(ThreadEngine&&) = delete;
    ThreadEngine& operator=(ThreadEngine&&) = delete;

    /**
     * @brief Spawns all producer and consumer POSIX threads.
     */
    void start();

    /**
     * @brief Requests workers to stop and broadcasts to all blocked buffer waiters.
     * @param drain True for graceful drain (stops producers, lets consumers empty the ring).
     *              False for immediate abort of both producers and consumers.
     */
    void request_stop(bool drain) noexcept;

    /**
     * @brief Blocks until all producer and consumer threads have exited and been joined.
     */
    void join() noexcept;

    bool is_running() const noexcept;
    bool was_stopped() const noexcept;
    bool was_aborted() const noexcept;

    std::size_t active_producers() const noexcept;
    std::size_t active_consumers() const noexcept;

    const EngineConfig& config() const noexcept { return config_; }
    BoundedBuffer<WorkItem>& buffer() noexcept { return buffer_; }
    const BoundedBuffer<WorkItem>& buffer() const noexcept { return buffer_; }
    MetricsCollector& metrics() noexcept { return metrics_; }
    const MetricsCollector& metrics() const noexcept { return metrics_; }

    MetricsSnapshot snapshot() const;
    std::vector<std::string> errors() const;

    /**
     * @brief Deterministic mix hash used to tag each item payload for integrity verification.
     */
    static std::uint64_t compute_payload(std::uint64_t sequence_id, std::uint32_t producer_id) noexcept;

    void run_producer(std::uint32_t worker_id);
    void run_consumer(std::uint32_t worker_id);

    /**
     * @brief Structured context passed to POSIX pthread_create entry trampoline.
     */
    struct WorkerContext {
        ThreadEngine* engine = nullptr;
        std::uint32_t worker_id = 0;
        bool is_producer = false;
    };

private:
    void record_error(const std::string& message);
    void sleep_interruptible_ms(std::uint32_t delay_ms) const noexcept;
    void mark_producer_finished() noexcept;
    void mark_consumer_finished() noexcept;

    EngineConfig config_;
    Logger& logger_;
    BoundedBuffer<WorkItem> buffer_;
    MetricsCollector metrics_;

    std::vector<WorkerContext> producer_contexts_;
    std::vector<WorkerContext> consumer_contexts_;
    std::vector<pthread_t> producer_threads_;
    std::vector<pthread_t> consumer_threads_;

    bool started_ = false;
    bool joined_ = false;

    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> aborted_{false};
    std::atomic<std::uint64_t> next_sequence_id_{0};
    std::atomic<std::size_t> remaining_producers_{0};
    std::atomic<std::size_t> active_producers_{0};
    std::atomic<std::size_t> active_consumers_{0};

    mutable PthreadMutex error_mutex_;
    std::vector<std::string> errors_;
};

}  // namespace buffer_bridge

#endif  // BUFFER_BRIDGE_THREAD_POOL_HPP
