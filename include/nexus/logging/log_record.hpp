#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::logging {

// Declaration order defines severity. The threshold is inclusive.
enum class Level : std::uint8_t { debug, info, warning, error, critical };

struct LogRecord {
    std::chrono::system_clock::time_point timestamp;
    int thread_id;
    Level level;
    std::string component;
    std::string message;

    // One line in UTC. The output destination supplies the newline.
    [[nodiscard]] std::string format() const;
};

class Logger {
  public:
    using Clock = std::function<std::chrono::system_clock::time_point()>;
    explicit Logger(Level threshold = Level::info, Clock clock = std::chrono::system_clock::now);

    // Capture the calling thread and own both strings before handing the record off.
    [[nodiscard]] std::optional<LogRecord> make_record(Level level, std::string_view component,
                                                       std::string_view message) const;

  private:
    Level threshold_;
    Clock clock_;
};

} // namespace nexus::logging
