#include "buffer_bridge/thread_pool.hpp"

#include <algorithm>
#include <cerrno>
#include <ctime>
#include <exception>
#include <stdexcept>
#include <system_error>

namespace buffer_bridge {

namespace {

constexpr std::uint32_t kSleepSliceMs = 10;

}  // namespace

extern "C" void* buffer_bridge_pthread_trampoline(void* arg);

ThreadEngine::ThreadEngine(const EngineConfig& config, Logger& logger)
    : config_(config),
      logger_(logger),
      buffer_(config.capacity, config.policy) {
    if (config_.producers == 0) {
        throw std::invalid_argument("ThreadEngine requires at least 1 producer thread");
    }
    if (config_.consumers == 0) {
        throw std::invalid_argument("ThreadEngine requires at least 1 consumer thread");
    }
    metrics_.reserve_latency_samples(static_cast<std::size_t>(
        std::min<std::uint64_t>(config_.total_items, MetricsCollector::kDefaultMaxSamples)));
}

ThreadEngine::~ThreadEngine() noexcept {
    if (started_ && !joined_) {
        request_stop(false);
        join();
    }
}

std::uint64_t ThreadEngine::compute_payload(std::uint64_t sequence_id, std::uint32_t producer_id) noexcept {
    std::uint64_t x = sequence_id ^ (static_cast<std::uint64_t>(producer_id) * 0x9E3779B97F4A7C15ULL);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

void ThreadEngine::start() {
    if (started_) {
        throw std::logic_error("ThreadEngine::start() called more than once");
    }

    producer_contexts_.resize(config_.producers);
    consumer_contexts_.resize(config_.consumers);
    producer_threads_.resize(config_.producers);
    consumer_threads_.resize(config_.consumers);

    remaining_producers_.store(config_.producers, std::memory_order_release);
    active_producers_.store(config_.producers, std::memory_order_release);
    active_consumers_.store(config_.consumers, std::memory_order_release);
    next_sequence_id_.store(0, std::memory_order_release);
    stop_requested_.store(false, std::memory_order_release);
    aborted_.store(false, std::memory_order_release);

    metrics_.mark_start();

    std::size_t spawned_consumers = 0;
    std::size_t spawned_producers = 0;

    try {
        // Spawn consumers first so they are ready to drain immediately as producers start.
        for (std::size_t i = 0; i < config_.consumers; ++i) {
            consumer_contexts_[i] = WorkerContext{this, static_cast<std::uint32_t>(i), false};
            const int rc = pthread_create(
                &consumer_threads_[i],
                nullptr,
                buffer_bridge_pthread_trampoline,
                &consumer_contexts_[i]);
            if (rc != 0) {
                throw std::system_error(rc, std::generic_category(), "pthread_create (consumer) failed");
            }
            ++spawned_consumers;
        }

        for (std::size_t i = 0; i < config_.producers; ++i) {
            producer_contexts_[i] = WorkerContext{this, static_cast<std::uint32_t>(i), true};
            const int rc = pthread_create(
                &producer_threads_[i],
                nullptr,
                buffer_bridge_pthread_trampoline,
                &producer_contexts_[i]);
            if (rc != 0) {
                throw std::system_error(rc, std::generic_category(), "pthread_create (producer) failed");
            }
            ++spawned_producers;
        }
    } catch (...) {
        // Strict rollback: wake and join every thread that was already created.
        aborted_.store(true, std::memory_order_release);
        stop_requested_.store(true, std::memory_order_release);
        buffer_.shutdown(false);
        for (std::size_t i = 0; i < spawned_producers; ++i) {
            (void)pthread_join(producer_threads_[i], nullptr);
        }
        for (std::size_t i = 0; i < spawned_consumers; ++i) {
            (void)pthread_join(consumer_threads_[i], nullptr);
        }
        active_producers_.store(0, std::memory_order_release);
        active_consumers_.store(0, std::memory_order_release);
        remaining_producers_.store(0, std::memory_order_release);
        metrics_.mark_stop();
        throw;
    }

    started_ = true;
    joined_ = false;
}

void ThreadEngine::request_stop(bool drain) noexcept {
    stop_requested_.store(true, std::memory_order_release);
    if (!drain) {
        aborted_.store(true, std::memory_order_release);
    }
    buffer_.shutdown(drain);
}

void ThreadEngine::join() noexcept {
    if (!started_ || joined_) {
        return;
    }
    for (std::size_t i = 0; i < producer_threads_.size(); ++i) {
        (void)pthread_join(producer_threads_[i], nullptr);
    }
    for (std::size_t i = 0; i < consumer_threads_.size(); ++i) {
        (void)pthread_join(consumer_threads_[i], nullptr);
    }
    active_producers_.store(0, std::memory_order_release);
    active_consumers_.store(0, std::memory_order_release);
    metrics_.mark_stop();
    joined_ = true;
}

bool ThreadEngine::is_running() const noexcept {
    if (!started_ || joined_) {
        return false;
    }
    return active_producers_.load(std::memory_order_acquire) > 0 ||
           active_consumers_.load(std::memory_order_acquire) > 0;
}

bool ThreadEngine::was_stopped() const noexcept {
    return stop_requested_.load(std::memory_order_acquire);
}

bool ThreadEngine::was_aborted() const noexcept {
    return aborted_.load(std::memory_order_acquire);
}

std::size_t ThreadEngine::active_producers() const noexcept {
    return active_producers_.load(std::memory_order_acquire);
}

std::size_t ThreadEngine::active_consumers() const noexcept {
    return active_consumers_.load(std::memory_order_acquire);
}

MetricsSnapshot ThreadEngine::snapshot() const {
    const BufferSnapshot buf_snap = buffer_.snapshot();
    return metrics_.snapshot(&buf_snap);
}

std::vector<std::string> ThreadEngine::errors() const {
    MutexGuard lock(error_mutex_);
    return errors_;
}

void ThreadEngine::record_error(const std::string& message) {
    MutexGuard lock(error_mutex_);
    errors_.push_back(message);
}

void ThreadEngine::sleep_interruptible_ms(std::uint32_t delay_ms) const noexcept {
    std::uint32_t remaining = delay_ms;
    while (remaining > 0 &&
           !stop_requested_.load(std::memory_order_acquire) &&
           !aborted_.load(std::memory_order_acquire)) {
        const std::uint32_t slice = (remaining > kSleepSliceMs) ? kSleepSliceMs : remaining;
        struct timespec req {};
        req.tv_sec = 0;
        req.tv_nsec = static_cast<long>(slice) * 1000000L;
        struct timespec rem {};
        while (nanosleep(&req, &rem) == -1 && errno == EINTR) {
            if (stop_requested_.load(std::memory_order_acquire) ||
                aborted_.load(std::memory_order_acquire)) {
                return;
            }
            req = rem;
        }
        remaining -= slice;
    }
}

void ThreadEngine::mark_producer_finished() noexcept {
    active_producers_.fetch_sub(1, std::memory_order_acq_rel);
    if (remaining_producers_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        // Last producer exiting: close ring so consumers drain and terminate cleanly.
        buffer_.close();
    }
}

void ThreadEngine::mark_consumer_finished() noexcept {
    active_consumers_.fetch_sub(1, std::memory_order_acq_rel);
}

void ThreadEngine::run_producer(std::uint32_t worker_id) {
    const std::string tag = "P" + std::to_string(worker_id);
    std::uint64_t produced_local = 0;
    std::uint64_t dropped_local = 0;

    try {
        logger_.debug(tag, "Producer started");
        while (!stop_requested_.load(std::memory_order_acquire)) {
            const std::uint64_t seq = next_sequence_id_.fetch_add(1, std::memory_order_relaxed);
            if (seq >= config_.total_items) {
                break;
            }

            if (config_.producer_delay_ms > 0) {
                sleep_interruptible_ms(config_.producer_delay_ms);
                if (stop_requested_.load(std::memory_order_acquire)) {
                    break;
                }
            }

            WorkItem item;
            item.sequence_id = seq;
            item.producer_id = worker_id;
            item.payload = compute_payload(seq, worker_id);
            item.enqueued_at = std::chrono::steady_clock::now();

            const PushStatus status = buffer_.push(item);
            if (status == PushStatus::CLOSED) {
                break;
            }
            ++produced_local;
            metrics_.record_produced();
            if (status == PushStatus::DROPPED_OLDEST) {
                ++dropped_local;
                metrics_.record_dropped();
            }
        }
        logger_.debug(tag,
                      "Producer exited (pushed=" + std::to_string(produced_local) +
                          ", evicted_oldest=" + std::to_string(dropped_local) + ")");
    } catch (const std::exception& ex) {
        const std::string msg = tag + " fatal exception: " + ex.what();
        record_error(msg);
        logger_.error(tag, msg);
        request_stop(false);
    } catch (...) {
        const std::string msg = tag + " fatal unknown exception";
        record_error(msg);
        logger_.error(tag, msg);
        request_stop(false);
    }

    mark_producer_finished();
}

void ThreadEngine::run_consumer(std::uint32_t worker_id) {
    const std::string tag = "C" + std::to_string(worker_id);
    std::uint64_t consumed_local = 0;

    try {
        logger_.debug(tag, "Consumer started");
        while (!aborted_.load(std::memory_order_acquire)) {
            std::optional<WorkItem> item = buffer_.pop();
            if (!item.has_value()) {
                break;
            }

            const auto dequeued_at = std::chrono::steady_clock::now();
            const double latency_us =
                std::chrono::duration<double, std::micro>(dequeued_at - item->enqueued_at).count();

            if (item->payload != compute_payload(item->sequence_id, item->producer_id)) {
                throw std::runtime_error("Payload integrity mismatch for sequence_id=" +
                                         std::to_string(item->sequence_id));
            }

            metrics_.record_latency_us(latency_us);
            metrics_.record_consumed();
            ++consumed_local;

            if (config_.consumer_delay_ms > 0) {
                sleep_interruptible_ms(config_.consumer_delay_ms);
            }
        }
        logger_.debug(tag, "Consumer exited (consumed=" + std::to_string(consumed_local) + ")");
    } catch (const std::exception& ex) {
        const std::string msg = tag + " fatal exception: " + ex.what();
        record_error(msg);
        logger_.error(tag, msg);
        request_stop(false);
    } catch (...) {
        const std::string msg = tag + " fatal unknown exception";
        record_error(msg);
        logger_.error(tag, msg);
        request_stop(false);
    }

    mark_consumer_finished();
}

extern "C" void* buffer_bridge_pthread_trampoline(void* arg) {
    if (arg == nullptr) {
        return nullptr;
    }
    auto* ctx = static_cast<ThreadEngine::WorkerContext*>(arg);
    if (ctx->engine == nullptr) {
        return nullptr;
    }
    if (ctx->is_producer) {
        ctx->engine->run_producer(ctx->worker_id);
    } else {
        ctx->engine->run_consumer(ctx->worker_id);
    }
    return nullptr;
}

}  // namespace buffer_bridge
