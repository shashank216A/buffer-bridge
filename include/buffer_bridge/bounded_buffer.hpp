#ifndef BUFFER_BRIDGE_BOUNDED_BUFFER_HPP
#define BUFFER_BRIDGE_BOUNDED_BUFFER_HPP

#include "buffer_bridge/pthread_raii.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace buffer_bridge {

/**
 * @brief Configurable backpressure strategy when pushing to a full buffer.
 */
enum class OverflowPolicy {
    BLOCK,        ///< Producers block until a slot opens or shutdown occurs.
    DROP_OLDEST   ///< Overwrite the oldest unread element (real-time telemetry).
};

/**
 * @brief Result returned by BoundedBuffer::push().
 */
enum class PushStatus {
    OK,              ///< Item enqueued without evicting an older item.
    DROPPED_OLDEST,  ///< Oldest item was evicted to make room for the new item.
    CLOSED           ///< Buffer is closed or aborted; item was not enqueued.
};

/**
 * @brief Consistent point-in-time snapshot of BoundedBuffer state and counters.
 *
 * Conservation invariant (holds at every quiescent point and under the mutex):
 *   total_pushed == total_popped + total_dropped + size
 */
struct BufferSnapshot {
    std::size_t size = 0;
    std::size_t capacity = 0;
    std::size_t peak_size = 0;
    std::uint64_t total_pushed = 0;
    std::uint64_t total_popped = 0;
    std::uint64_t total_dropped = 0;
    std::uint64_t producer_waits = 0;
    std::uint64_t consumer_waits = 0;
    bool producers_closed = false;
    bool aborted = false;
};

inline std::string overflow_policy_to_string(OverflowPolicy policy) {
    switch (policy) {
        case OverflowPolicy::BLOCK:
            return "block";
        case OverflowPolicy::DROP_OLDEST:
            return "drop_oldest";
    }
    return "unknown";
}

inline bool parse_overflow_policy(const std::string& raw, OverflowPolicy& out) {
    std::string normalized;
    normalized.reserve(raw.size());
    for (unsigned char ch : raw) {
        normalized.push_back(static_cast<char>(std::tolower(ch)));
    }
    std::replace(normalized.begin(), normalized.end(), '-', '_');

    if (normalized == "block") {
        out = OverflowPolicy::BLOCK;
        return true;
    }
    if (normalized == "drop_oldest") {
        out = OverflowPolicy::DROP_OLDEST;
        return true;
    }
    return false;
}

/**
 * @brief Thread-safe bounded circular ring buffer synchronized with POSIX mutex & condvars.
 *
 * Synchronization guarantees:
 * - Single mutex protects all ring state, indices, and counters (total lock order -> deadlock-free).
 * - All pthread_cond_wait calls execute inside while-loops checking exact state predicates
 *   (immune to spurious wakeups and Mesa-monitor races).
 * - Every successful push signals not_empty_ and every pop in BLOCK mode signals not_full_
 *   to eliminate lost-wakeup edge cases.
 * - Elements are stored in std::optional<T>, supporting move-only types and immediate destruction
 *   upon dequeue or eviction with zero manual lifetime management.
 */
template <typename T>
class BoundedBuffer {
public:
    explicit BoundedBuffer(std::size_t capacity, OverflowPolicy policy = OverflowPolicy::BLOCK)
        : storage_(capacity), capacity_(capacity), policy_(policy) {
        if (capacity == 0) {
            throw std::invalid_argument("BoundedBuffer capacity must be greater than zero");
        }
    }

    ~BoundedBuffer() noexcept = default;

    BoundedBuffer(const BoundedBuffer&) = delete;
    BoundedBuffer& operator=(const BoundedBuffer&) = delete;
    BoundedBuffer(BoundedBuffer&&) = delete;
    BoundedBuffer& operator=(BoundedBuffer&&) = delete;

    /**
     * @brief Enqueues an item according to the configured OverflowPolicy.
     */
    PushStatus push(T item) {
        MutexGuard lock(mutex_);

        if (policy_ == OverflowPolicy::BLOCK) {
            while (count_ == capacity_ && !producers_closed_ && !aborted_) {
                ++producer_waits_;
                not_full_.wait(mutex_);
            }
            if (producers_closed_ || aborted_) {
                return PushStatus::CLOSED;
            }

            storage_[tail_].emplace(std::move(item));
            tail_ = (tail_ + 1) % capacity_;
            ++count_;
            ++total_pushed_;
            if (count_ > peak_size_) {
                peak_size_ = count_;
            }

            not_empty_.signal();
            return PushStatus::OK;
        }

        // DROP_OLDEST policy: never blocks on full buffer.
        if (producers_closed_ || aborted_) {
            return PushStatus::CLOSED;
        }

        bool dropped = false;
        if (count_ == capacity_) {
            storage_[head_].reset();
            head_ = (head_ + 1) % capacity_;
            --count_;
            ++total_dropped_;
            dropped = true;
        }

        storage_[tail_].emplace(std::move(item));
        tail_ = (tail_ + 1) % capacity_;
        ++count_;
        ++total_pushed_;
        if (count_ > peak_size_) {
            peak_size_ = count_;
        }

        not_empty_.signal();
        return dropped ? PushStatus::DROPPED_OLDEST : PushStatus::OK;
    }

    /**
     * @brief Dequeues the oldest item, blocking until data is available or shutdown occurs.
     * @return std::nullopt when aborted, or when closed and completely drained.
     */
    std::optional<T> pop() {
        MutexGuard lock(mutex_);

        while (count_ == 0 && !producers_closed_ && !aborted_) {
            ++consumer_waits_;
            not_empty_.wait(mutex_);
        }

        if (aborted_ || (count_ == 0 && producers_closed_)) {
            return std::nullopt;
        }

        std::optional<T> item;
        item.emplace(std::move(*storage_[head_]));
        storage_[head_].reset();
        head_ = (head_ + 1) % capacity_;
        --count_;
        ++total_popped_;

        if (policy_ == OverflowPolicy::BLOCK) {
            not_full_.signal();
        }
        return item;
    }

    /**
     * @brief Convenience wrapper writing the dequeued value into @p out.
     * @return false when aborted or closed and fully drained.
     */
    bool pop(T& out) {
        std::optional<T> item = pop();
        if (!item.has_value()) {
            return false;
        }
        out = std::move(*item);
        return true;
    }

    /**
     * @brief Marks the producer side as closed and wakes all blocked waiters.
     *
     * Remaining items in the ring stay readable until completely drained.
     */
    void close() {
        shutdown(true);
    }

    /**
     * @brief Initiates shutdown and wakes every blocked producer and consumer.
     * @param drain If true, consumers finish draining queued items before exiting.
     *              If false, consumers abort immediately and exit.
     */
    void shutdown(bool drain) {
        MutexGuard lock(mutex_);
        producers_closed_ = true;
        if (!drain) {
            aborted_ = true;
        }
        not_empty_.broadcast();
        not_full_.broadcast();
    }

    std::size_t capacity() const noexcept {
        return capacity_;
    }

    OverflowPolicy policy() const noexcept {
        return policy_;
    }

    std::size_t size() const {
        MutexGuard lock(mutex_);
        return count_;
    }

    bool empty() const {
        MutexGuard lock(mutex_);
        return count_ == 0;
    }

    bool full() const {
        MutexGuard lock(mutex_);
        return count_ == capacity_;
    }

    bool is_closed() const {
        MutexGuard lock(mutex_);
        return producers_closed_;
    }

    bool is_aborted() const {
        MutexGuard lock(mutex_);
        return aborted_;
    }

    BufferSnapshot snapshot() const {
        MutexGuard lock(mutex_);
        BufferSnapshot snap;
        snap.size = count_;
        snap.capacity = capacity_;
        snap.peak_size = peak_size_;
        snap.total_pushed = total_pushed_;
        snap.total_popped = total_popped_;
        snap.total_dropped = total_dropped_;
        snap.producer_waits = producer_waits_;
        snap.consumer_waits = consumer_waits_;
        snap.producers_closed = producers_closed_;
        snap.aborted = aborted_;
        return snap;
    }

private:
    std::vector<std::optional<T>> storage_;
    const std::size_t capacity_;
    const OverflowPolicy policy_;

    mutable PthreadMutex mutex_;
    PthreadCond not_full_;
    PthreadCond not_empty_;

    std::size_t head_ = 0;
    std::size_t tail_ = 0;
    std::size_t count_ = 0;
    std::size_t peak_size_ = 0;

    std::uint64_t total_pushed_ = 0;
    std::uint64_t total_popped_ = 0;
    std::uint64_t total_dropped_ = 0;
    std::uint64_t producer_waits_ = 0;
    std::uint64_t consumer_waits_ = 0;

    bool producers_closed_ = false;
    bool aborted_ = false;
};

}  // namespace buffer_bridge

#endif  // BUFFER_BRIDGE_BOUNDED_BUFFER_HPP
