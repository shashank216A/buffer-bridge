#include "buffer_bridge/logger.hpp"

#include <unistd.h>

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ctime>

namespace buffer_bridge {

std::string log_level_to_string(LogLevel level) {
    switch (level) {
        case LogLevel::DEBUG:
            return "DEBUG";
        case LogLevel::INFO:
            return "INFO";
        case LogLevel::WARN:
            return "WARN";
        case LogLevel::ERROR:
            return "ERROR";
        case LogLevel::QUIET:
            return "QUIET";
    }
    return "INFO";
}

bool parse_log_level(const std::string& raw, LogLevel& out) {
    std::string normalized;
    normalized.reserve(raw.size());
    for (unsigned char ch : raw) {
        normalized.push_back(static_cast<char>(std::tolower(ch)));
    }

    if (normalized == "debug") {
        out = LogLevel::DEBUG;
        return true;
    }
    if (normalized == "info") {
        out = LogLevel::INFO;
        return true;
    }
    if (normalized == "warn" || normalized == "warning") {
        out = LogLevel::WARN;
        return true;
    }
    if (normalized == "error") {
        out = LogLevel::ERROR;
        return true;
    }
    if (normalized == "quiet" || normalized == "off" || normalized == "none") {
        out = LogLevel::QUIET;
        return true;
    }
    return false;
}

Logger::Logger(LogLevel level, FILE* stream)
    : level_(static_cast<int>(level)),
      stream_(stream != nullptr ? stream : stderr),
      color_enabled_(false) {
    const int fd = fileno(stream_);
    const char* no_color = std::getenv("NO_COLOR");
    if (fd >= 0 && isatty(fd) == 1 && (no_color == nullptr || no_color[0] == '\0')) {
        color_enabled_ = true;
    }
}

void Logger::set_level(LogLevel level) noexcept {
    level_.store(static_cast<int>(level), std::memory_order_release);
}

LogLevel Logger::level() const noexcept {
    return static_cast<LogLevel>(level_.load(std::memory_order_acquire));
}

bool Logger::should_log(LogLevel level) const noexcept {
    const int current = level_.load(std::memory_order_acquire);
    return current < static_cast<int>(LogLevel::QUIET) && static_cast<int>(level) >= current;
}

void Logger::set_stream(FILE* stream) {
    MutexGuard lock(mutex_);
    stream_ = (stream != nullptr) ? stream : stderr;
}

void Logger::set_color_enabled(bool enabled) noexcept {
    MutexGuard lock(mutex_);
    color_enabled_ = enabled;
}

const char* Logger::level_color(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::DEBUG:
            return "\033[36m";  // Cyan
        case LogLevel::INFO:
            return "\033[32m";  // Green
        case LogLevel::WARN:
            return "\033[33m";  // Yellow
        case LogLevel::ERROR:
            return "\033[31m";  // Red
        case LogLevel::QUIET:
            return "";
    }
    return "";
}

void Logger::log(LogLevel level, const std::string& component, const std::string& message) {
    if (!should_log(level)) {
        return;
    }

    const auto now = std::chrono::system_clock::now();
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t now_t = std::chrono::system_clock::to_time_t(now);
    struct tm local_tm {};
    localtime_r(&now_t, &local_tm);

    char timestamp[32];
    std::snprintf(timestamp,
                  sizeof(timestamp),
                  "%02d:%02d:%02d.%03ld",
                  local_tm.tm_hour,
                  local_tm.tm_min,
                  local_tm.tm_sec,
                  static_cast<long>(now_ms.count()));

    const std::string tag = log_level_to_string(level);

    MutexGuard lock(mutex_);
    if (color_enabled_) {
        std::fprintf(stream_,
                     "[%s] %s%-5s\033[0m [%s] %s\n",
                     timestamp,
                     level_color(level),
                     tag.c_str(),
                     component.c_str(),
                     message.c_str());
    } else {
        std::fprintf(stream_,
                     "[%s] %-5s [%s] %s\n",
                     timestamp,
                     tag.c_str(),
                     component.c_str(),
                     message.c_str());
    }
    std::fflush(stream_);
}

void Logger::debug(const std::string& component, const std::string& message) {
    log(LogLevel::DEBUG, component, message);
}

void Logger::info(const std::string& component, const std::string& message) {
    log(LogLevel::INFO, component, message);
}

void Logger::warn(const std::string& component, const std::string& message) {
    log(LogLevel::WARN, component, message);
}

void Logger::error(const std::string& component, const std::string& message) {
    log(LogLevel::ERROR, component, message);
}

}  // namespace buffer_bridge
