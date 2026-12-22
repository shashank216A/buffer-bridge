#ifndef BUFFER_BRIDGE_CLI_PARSER_HPP
#define BUFFER_BRIDGE_CLI_PARSER_HPP

#include "buffer_bridge/bounded_buffer.hpp"
#include "buffer_bridge/logger.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace buffer_bridge {

/**
 * @brief Validated command-line configuration for the buffer-bridge executable.
 */
struct CliOptions {
    std::size_t producers = 4;
    std::size_t consumers = 4;
    std::size_t capacity = 16;
    std::uint64_t items = 1000;
    bool items_specified = false;
    OverflowPolicy policy = OverflowPolicy::BLOCK;
    std::uint32_t producer_delay_ms = 0;
    std::uint32_t consumer_delay_ms = 0;
    LogLevel log_level = LogLevel::INFO;
    std::string export_csv_path;
    std::string export_json_path;
    bool benchmark_mode = false;
    bool no_dashboard = false;
    bool show_help = false;
};

/**
 * @brief Outcome of parsing command-line arguments.
 */
enum class ParseStatus {
    OK,
    HELP,
    ERROR
};

/**
 * @brief Strict, exception-free CLI argument parser supporting both `--flag val` and `--flag=val`.
 */
class CliParser {
public:
    static ParseStatus parse(int argc, char* argv[], CliOptions& out, std::string& error_out);
    static std::string usage(const char* program_name);

private:
    static bool parse_uint64_strict(const std::string& text, std::uint64_t& out);
};

}  // namespace buffer_bridge

#endif  // BUFFER_BRIDGE_CLI_PARSER_HPP
