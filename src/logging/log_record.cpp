#include <nexus/logging/log_record.hpp>

#include <unistd.h>

#include <array>
#include <format>
#include <stdexcept>
#include <utility>

namespace nexus::logging {
namespace {

constexpr std::array<std::string_view, 5> names{"DEBUG", "INFO", "WARNING", "ERROR", "CRITICAL"};

// Preserve field boundaries even when a message contains quotes or a line break.
void append_quoted(std::string& line, std::string_view text) {
    line += '"';
    for (const char ch : text) {
        switch (ch) {
        case '"':
        case '\\':
            line += '\\';
            line += ch;
            break;
        case '\n':
            line += "\\n";
            break;
        case '\r':
            line += "\\r";
            break;
        case '\t':
            line += "\\t";
            break;
        default:
            const auto byte = static_cast<unsigned char>(ch);
            if (byte < 0x20 || byte == 0x7f) {
                line += std::format("\\x{:02X}", byte);
            } else {
                line += ch;
            }
        }
    }
    line += '"';
}

} // namespace

std::string LogRecord::format() const {
    const auto time = std::chrono::floor<std::chrono::milliseconds>(timestamp);
    auto line = std::format("{:%FT%TZ} {} tid={} component=", time,
                            names.at(std::to_underlying(level)), thread_id);
    append_quoted(line, component);
    line += " message=";
    append_quoted(line, message);
    return line;
}

Logger::Logger(Level threshold, Clock clock) : threshold_(threshold), clock_(std::move(clock)) {
    if (!clock_) {
        throw std::invalid_argument("Logger needs a clock");
    }
}

std::optional<LogRecord> Logger::make_record(Level level, std::string_view component,
                                             std::string_view message) const {
    if (level < threshold_) {
        return std::nullopt;
    }
    return LogRecord{clock_(), ::gettid(), level, std::string(component), std::string(message)};
}

} // namespace nexus::logging
