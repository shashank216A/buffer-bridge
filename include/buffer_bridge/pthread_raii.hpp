#ifndef BUFFER_BRIDGE_PTHREAD_RAII_HPP
#define BUFFER_BRIDGE_PTHREAD_RAII_HPP

#include <pthread.h>

#include <cerrno>
#include <cstdint>
#include <ctime>
#include <system_error>

namespace buffer_bridge {

/**
 * @brief Non-copyable, non-movable RAII wrapper for pthread_mutex_t.
 */
class PthreadMutex {
public:
    PthreadMutex() {
        const int rc = pthread_mutex_init(&mutex_, nullptr);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_mutex_init failed");
        }
    }

    ~PthreadMutex() noexcept {
        (void)pthread_mutex_destroy(&mutex_);
    }

    PthreadMutex(const PthreadMutex&) = delete;
    PthreadMutex& operator=(const PthreadMutex&) = delete;
    PthreadMutex(PthreadMutex&&) = delete;
    PthreadMutex& operator=(PthreadMutex&&) = delete;

    void lock() const {
        const int rc = pthread_mutex_lock(&mutex_);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_mutex_lock failed");
        }
    }

    bool try_lock() const noexcept {
        return pthread_mutex_trylock(&mutex_) == 0;
    }

    void unlock() const noexcept {
        (void)pthread_mutex_unlock(&mutex_);
    }

    pthread_mutex_t* native_handle() const noexcept {
        return &mutex_;
    }

private:
    mutable pthread_mutex_t mutex_{};
};

/**
 * @brief Scoped RAII lock guard for PthreadMutex.
 */
class MutexGuard {
public:
    explicit MutexGuard(const PthreadMutex& mutex) : mutex_(mutex) {
        mutex_.lock();
    }

    ~MutexGuard() noexcept {
        mutex_.unlock();
    }

    MutexGuard(const MutexGuard&) = delete;
    MutexGuard& operator=(const MutexGuard&) = delete;
    MutexGuard(MutexGuard&&) = delete;
    MutexGuard& operator=(MutexGuard&&) = delete;

private:
    const PthreadMutex& mutex_;
};

/**
 * @brief Non-copyable, non-movable RAII wrapper for pthread_cond_t.
 *
 * Uses CLOCK_MONOTONIC for timed waits on Linux/POSIX platforms that support it
 * so deadlines remain immune to wall-clock adjustments.
 */
class PthreadCond {
public:
    PthreadCond() {
        pthread_condattr_t attr;
        int rc = pthread_condattr_init(&attr);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_condattr_init failed");
        }

#if defined(__linux__) || (defined(_POSIX_TIMERS) && _POSIX_TIMERS > 0 && defined(CLOCK_MONOTONIC) && !defined(__APPLE__))
        rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        if (rc == 0) {
            monotonic_clock_ = true;
        }
#endif

        rc = pthread_cond_init(&cond_, &attr);
        (void)pthread_condattr_destroy(&attr);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_cond_init failed");
        }
    }

    ~PthreadCond() noexcept {
        (void)pthread_cond_destroy(&cond_);
    }

    PthreadCond(const PthreadCond&) = delete;
    PthreadCond& operator=(const PthreadCond&) = delete;
    PthreadCond(PthreadCond&&) = delete;
    PthreadCond& operator=(PthreadCond&&) = delete;

    void wait(const PthreadMutex& mutex) const {
        const int rc = pthread_cond_wait(&cond_, mutex.native_handle());
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_cond_wait failed");
        }
    }

    /**
     * @brief Waits until signaled or until timeout_ms elapses.
     * @return true if the wait timed out, false if woken by signal/broadcast/spurious wakeup.
     */
    bool timed_wait_ms(const PthreadMutex& mutex, std::uint64_t timeout_ms) const {
        struct timespec deadline {};
        const clockid_t clock_id = monotonic_clock_ ? CLOCK_MONOTONIC : CLOCK_REALTIME;
        if (clock_gettime(clock_id, &deadline) != 0) {
            throw std::system_error(errno, std::generic_category(), "clock_gettime failed");
        }

        const std::uint64_t add_sec = timeout_ms / 1000ULL;
        const std::uint64_t add_nsec = (timeout_ms % 1000ULL) * 1000000ULL;
        deadline.tv_sec += static_cast<time_t>(add_sec);
        deadline.tv_nsec += static_cast<long>(add_nsec);
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec += 1;
            deadline.tv_nsec -= 1000000000L;
        }

        const int rc = pthread_cond_timedwait(&cond_, mutex.native_handle(), &deadline);
        if (rc == ETIMEDOUT) {
            return true;
        }
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_cond_timedwait failed");
        }
        return false;
    }

    void signal() const noexcept {
        (void)pthread_cond_signal(&cond_);
    }

    void broadcast() const noexcept {
        (void)pthread_cond_broadcast(&cond_);
    }

    pthread_cond_t* native_handle() const noexcept {
        return &cond_;
    }

private:
    mutable pthread_cond_t cond_{};
    bool monotonic_clock_ = false;
};

}  // namespace buffer_bridge

#endif  // BUFFER_BRIDGE_PTHREAD_RAII_HPP
