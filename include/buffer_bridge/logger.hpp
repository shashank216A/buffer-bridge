#ifndef BUFFER_BRIDGE_LOGGER_HPP
#define BUFFER_BRIDGE_LOGGER_HPP

#include "buffer_bridge/pthread_raii.hpp"

#include <atomic>
#include <cstdio>
#include <string>

namespace buffer_bridge {

/**
 * @brief Severity levels for the structured terminal logger.
 */
enum class LogLevel {
    DEBUG = 0,
    INFO = 1,
    WARN = 2,
    ERROR = 3,
    QUIET = 4
};

std::string log_level_to_string(LogLevel level);
bool parse_log_level(const std::string& raw, LogLevel& out);

/**
 * @brief Mutex-synchronized structured terminal logger.
 *
 * Uses an atomic fast-path level check so suppressed DEBUG messages avoid
 * locking overhead on hot paths.
 */
class Logger {
public:
    explicit Logger(LogLevel level = LogLevel::INFO, FILE* stream = stderr);

    ~Logger() noexcept = default;

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;
    Logger(Logger&&) = delete;
    Logger& operator=(Logger&&) = delete;

    void set_level(LogLevel level) noexcept;
    LogLevel level() const noexcept;
    bool should_log(LogLevel level) const noexcept;

    void set_stream(FILE* stream);
    void set_color_enabled(bool enabled) noexcept;

    void log(LogLevel level, const std::string& component, const std::string& message);

    void debug(const std::string& component, const std::string& message);
    void info(const std::string& component, const std::string& message);
    void warn(const std::string& component, const std::string& message);
    void error(const std::string& component, const std::string& message);

private:
    static const char* level_color(LogLevel level) noexcept;

    std::atomic<int> level_;
    mutable PthreadMutex mutex_;
    FILE* stream_;
    bool color_enabled_;
};

}  // namespace buffer_bridge

#endif  // BUFFER_BRIDGE_LOGGER_HPP
