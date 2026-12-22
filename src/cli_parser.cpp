#include "buffer_bridge/cli_parser.hpp"

#include <cerrno>
#include <cstdlib>
#include <sstream>

namespace buffer_bridge {

namespace {

constexpr std::size_t kMaxThreads = 256;
constexpr std::size_t kMaxCapacity = 1048576;
constexpr std::uint64_t kMaxDelayMs = 60000;

bool split_option(const std::string& arg, std::string& flag, std::string& inline_value, bool& has_inline) {
    const std::size_t eq_pos = arg.find('=');
    if (eq_pos == std::string::npos) {
        flag = arg;
        inline_value.clear();
        has_inline = false;
        return true;
    }
    flag = arg.substr(0, eq_pos);
    inline_value = arg.substr(eq_pos + 1);
    has_inline = true;
    return true;
}

bool acquire_value(int argc,
                   char* argv[],
                   int& index,
                   const std::string& flag,
                   const std::string& inline_value,
                   bool has_inline,
                   std::string& value_out,
                   std::string& error_out) {
    if (has_inline) {
        if (inline_value.empty()) {
            error_out = "Option " + flag + " requires a non-empty value.";
            return false;
        }
        value_out = inline_value;
        return true;
    }
    if (index + 1 >= argc) {
        error_out = "Option " + flag + " requires a value.";
        return false;
    }
    value_out = argv[++index];
    if (value_out.empty()) {
        error_out = "Option " + flag + " requires a non-empty value.";
        return false;
    }
    return true;
}

}  // namespace

bool CliParser::parse_uint64_strict(const std::string& text, std::uint64_t& out) {
    if (text.empty()) {
        return false;
    }
    for (unsigned char ch : text) {
        if (ch < '0' || ch > '9') {
            return false;
        }
    }

    errno = 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
    if (errno == ERANGE || end == text.c_str() || *end != '\0') {
        return false;
    }
    out = static_cast<std::uint64_t>(value);
    return true;
}

ParseStatus CliParser::parse(int argc, char* argv[], CliOptions& out, std::string& error_out) {
    out = CliOptions{};
    error_out.clear();

    for (int i = 1; i < argc; ++i) {
        const std::string raw_arg = argv[i];
        std::string flag;
        std::string inline_value;
        bool has_inline = false;
        split_option(raw_arg, flag, inline_value, has_inline);

        if (flag == "--help" || flag == "-h") {
            if (has_inline) {
                error_out = "Option " + flag + " does not accept a value.";
                return ParseStatus::ERROR;
            }
            out.show_help = true;
            return ParseStatus::HELP;
        }

        if (flag == "--benchmark") {
            if (has_inline) {
                error_out = "Option --benchmark does not accept a value.";
                return ParseStatus::ERROR;
            }
            out.benchmark_mode = true;
            continue;
        }

        if (flag == "--no-dashboard") {
            if (has_inline) {
                error_out = "Option --no-dashboard does not accept a value.";
                return ParseStatus::ERROR;
            }
            out.no_dashboard = true;
            continue;
        }

        std::string value;
        if (flag == "--producers") {
            if (!acquire_value(argc, argv, i, flag, inline_value, has_inline, value, error_out)) {
                return ParseStatus::ERROR;
            }
            std::uint64_t parsed = 0;
            if (!parse_uint64_strict(value, parsed) || parsed < 1 || parsed > kMaxThreads) {
                error_out = "Invalid --producers value '" + value + "' (expected integer in 1..256).";
                return ParseStatus::ERROR;
            }
            out.producers = static_cast<std::size_t>(parsed);
            continue;
        }

        if (flag == "--consumers") {
            if (!acquire_value(argc, argv, i, flag, inline_value, has_inline, value, error_out)) {
                return ParseStatus::ERROR;
            }
            std::uint64_t parsed = 0;
            if (!parse_uint64_strict(value, parsed) || parsed < 1 || parsed > kMaxThreads) {
                error_out = "Invalid --consumers value '" + value + "' (expected integer in 1..256).";
                return ParseStatus::ERROR;
            }
            out.consumers = static_cast<std::size_t>(parsed);
            continue;
        }

        if (flag == "--capacity") {
            if (!acquire_value(argc, argv, i, flag, inline_value, has_inline, value, error_out)) {
                return ParseStatus::ERROR;
            }
            std::uint64_t parsed = 0;
            if (!parse_uint64_strict(value, parsed) || parsed < 1 || parsed > kMaxCapacity) {
                error_out = "Invalid --capacity value '" + value + "' (expected integer in 1..1048576).";
                return ParseStatus::ERROR;
            }
            out.capacity = static_cast<std::size_t>(parsed);
            continue;
        }

        if (flag == "--items") {
            if (!acquire_value(argc, argv, i, flag, inline_value, has_inline, value, error_out)) {
                return ParseStatus::ERROR;
            }
            std::uint64_t parsed = 0;
            if (!parse_uint64_strict(value, parsed) || parsed < 1) {
                error_out = "Invalid --items value '" + value + "' (expected positive integer).";
                return ParseStatus::ERROR;
            }
            out.items = parsed;
            out.items_specified = true;
            continue;
        }

        if (flag == "--policy") {
            if (!acquire_value(argc, argv, i, flag, inline_value, has_inline, value, error_out)) {
                return ParseStatus::ERROR;
            }
            if (!parse_overflow_policy(value, out.policy)) {
                error_out = "Invalid --policy value '" + value + "' (expected 'block' or 'drop_oldest').";
                return ParseStatus::ERROR;
            }
            continue;
        }

        if (flag == "--producer-delay-ms") {
            if (!acquire_value(argc, argv, i, flag, inline_value, has_inline, value, error_out)) {
                return ParseStatus::ERROR;
            }
            std::uint64_t parsed = 0;
            if (!parse_uint64_strict(value, parsed) || parsed > kMaxDelayMs) {
                error_out = "Invalid --producer-delay-ms value '" + value + "' (expected 0..60000).";
                return ParseStatus::ERROR;
            }
            out.producer_delay_ms = static_cast<std::uint32_t>(parsed);
            continue;
        }

        if (flag == "--consumer-delay-ms") {
            if (!acquire_value(argc, argv, i, flag, inline_value, has_inline, value, error_out)) {
                return ParseStatus::ERROR;
            }
            std::uint64_t parsed = 0;
            if (!parse_uint64_strict(value, parsed) || parsed > kMaxDelayMs) {
                error_out = "Invalid --consumer-delay-ms value '" + value + "' (expected 0..60000).";
                return ParseStatus::ERROR;
            }
            out.consumer_delay_ms = static_cast<std::uint32_t>(parsed);
            continue;
        }

        if (flag == "--log-level") {
            if (!acquire_value(argc, argv, i, flag, inline_value, has_inline, value, error_out)) {
                return ParseStatus::ERROR;
            }
            if (!parse_log_level(value, out.log_level)) {
                error_out = "Invalid --log-level value '" + value +
                            "' (expected debug, info, warn, error, or quiet).";
                return ParseStatus::ERROR;
            }
            continue;
        }

        if (flag == "--export-csv") {
            if (!acquire_value(argc, argv, i, flag, inline_value, has_inline, value, error_out)) {
                return ParseStatus::ERROR;
            }
            out.export_csv_path = value;
            continue;
        }

        if (flag == "--export-json") {
            if (!acquire_value(argc, argv, i, flag, inline_value, has_inline, value, error_out)) {
                return ParseStatus::ERROR;
            }
            out.export_json_path = value;
            continue;
        }

        error_out = "Unknown option: " + raw_arg + ". Use --help to view supported flags.";
        return ParseStatus::ERROR;
    }

    return ParseStatus::OK;
}

std::string CliParser::usage(const char* program_name) {
    const std::string prog = (program_name != nullptr && program_name[0] != '\0')
                                 ? program_name
                                 : "buffer-bridge";
    std::ostringstream os;
    os << "buffer-bridge - Multithreaded POSIX Producer-Consumer Engine & Benchmark Suite\n\n"
       << "Usage:\n"
       << "  " << prog << " [options]\n\n"
       << "Options:\n"
       << "  --producers <n>          Number of producer threads (1..256, default: 4)\n"
       << "  --consumers <n>          Number of consumer threads (1..256, default: 4)\n"
       << "  --capacity <n>           Ring buffer capacity (1..1048576, default: 16)\n"
       << "  --items <n>              Total items to produce (default: 1000; 50000 in --benchmark)\n"
       << "  --policy <mode>          Backpressure policy: block | drop_oldest (default: block)\n"
       << "  --producer-delay-ms <ms> Per-item simulated producer delay in ms (0..60000, default: 0)\n"
       << "  --consumer-delay-ms <ms> Per-item simulated consumer delay in ms (0..60000, default: 0)\n"
       << "  --log-level <level>      Log verbosity: debug | info | warn | error | quiet (default: info)\n"
       << "  --export-csv <path>      Export metrics (or benchmark matrix) to CSV file\n"
       << "  --export-json <path>     Export metrics (or benchmark matrix) to JSON file\n"
       << "  --benchmark              Run throughput/latency matrix across capacities 4, 16, 64, 256\n"
       << "  --no-dashboard           Disable live interactive occupancy bar\n"
       << "  -h, --help               Show this help message and exit\n\n"
       << "Signal handling:\n"
       << "  First Ctrl+C (SIGINT/SIGTERM) stops producers and drains remaining items.\n"
       << "  Second Ctrl+C aborts immediately and wakes all blocked threads.\n";
    return os.str();
}

}  // namespace buffer_bridge
