#include <nexus/logging/log_record.hpp>

#include <gtest/gtest.h>

#include <unistd.h>

#include <array>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

using namespace std::chrono;
using nexus::logging::Level;
using nexus::logging::Logger;
using nexus::logging::LogRecord;

constexpr auto instant = sys_days{2024y / February / 29} + 12h + 34min + 56s + 7ms + 999us;

TEST(LogRecord, InfoThresholdChecksAllFiveLevelsWithAFixedClock) {
    int clock_reads = 0;
    const Logger logger(Level::info, [&] {
        ++clock_reads;
        return instant;
    });
    EXPECT_FALSE(logger.make_record(Level::debug, "network", "connected"));
    EXPECT_EQ(clock_reads, 0);

    struct Case {
        Level level;
        const char* name;
    };
    constexpr std::array<Case, 4> accepted{{
        {Level::info, "INFO"},
        {Level::warning, "WARNING"},
        {Level::error, "ERROR"},
        {Level::critical, "CRITICAL"},
    }};
    for (const auto& [level, name] : accepted) {
        SCOPED_TRACE(name);
        if (auto record = logger.make_record(level, "network", "connected")) {
            EXPECT_EQ(record->timestamp, instant);
            EXPECT_EQ(record->thread_id, ::gettid());
            EXPECT_EQ(record->level, level);
            EXPECT_EQ(record->format(), std::string("2024-02-29T12:34:56.007Z ") + name +
                                            " tid=" + std::to_string(::gettid()) +
                                            R"( component="network" message="connected")");
        } else {
            FAIL() << "Expected the level to pass the INFO threshold";
        }
    }
    EXPECT_EQ(clock_reads, 4);
}

TEST(LogRecord, DebugAndCriticalThresholdsIncludeTheirBoundaries) {
    const Logger verbose(Level::debug, [] { return system_clock::time_point{}; });
    if (auto record = verbose.make_record(Level::debug, "parser", "")) {
        EXPECT_EQ(record->format(),
                  "1970-01-01T00:00:00.000Z DEBUG tid=" + std::to_string(::gettid()) +
                      R"( component="parser" message="")");
    } else {
        FAIL() << "Expected DEBUG at the DEBUG threshold";
    }
    const Logger critical(Level::critical);
    EXPECT_FALSE(critical.make_record(Level::error, "parser", "bad header"));
    EXPECT_TRUE(critical.make_record(Level::critical, "parser", "startup failed"));
}

TEST(LogRecord, FormattingKeepsArbitraryTextOnOneLine) {
    using namespace std::string_literals;
    const LogRecord record{instant, 42, Level::error, "net\"\\", "first\nsecond\r\t\0\x1b"s};
    const auto line = record.format();
    EXPECT_EQ(
        line,
        R"(2024-02-29T12:34:56.007Z ERROR tid=42 component="net\"\\" message="first\nsecond\r\t\x00\x1B")");
    EXPECT_EQ(record.format(), line);
}

TEST(LogRecord, KeepsTheSourceThreadAndTextAfterTheWorkerExits) {
    const Logger logger;
    EXPECT_FALSE(logger.make_record(Level::debug, "worker", "idle"));
    std::optional<LogRecord> record;
    int source_tid = 0;
    std::jthread worker([&] {
        source_tid = ::gettid();
        const std::string component = "worker";
        const std::string message = "finished";
        record = logger.make_record(Level::info, component, message);
    });
    worker.join();
    ASSERT_NE(source_tid, ::gettid());
    if (record) {
        EXPECT_EQ(record->thread_id, source_tid);
        EXPECT_EQ(record->component, "worker");
        EXPECT_EQ(record->message, "finished");
        EXPECT_TRUE(record->format().ends_with(" INFO tid=" + std::to_string(source_tid) +
                                               R"( component="worker" message="finished")"));
    } else {
        FAIL() << "Expected INFO to pass the default threshold";
    }
}

TEST(LogRecord, RejectsAnEmptyClock) {
    EXPECT_THROW((void)Logger(Level::info, {}), std::invalid_argument);
}

} // namespace
