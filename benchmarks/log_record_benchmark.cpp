#include <nexus/logging/log_record.hpp>

#include <benchmark/benchmark.h>

namespace {

using nexus::logging::Level;

// Include capture and formatting for accepted events. Neither path writes to a sink.
void BM_LogRecord(benchmark::State& state, Level level) {
    const nexus::logging::Logger logger(Level::info);
    for ([[maybe_unused]] auto _ : state) {
        if (auto record = logger.make_record(level, "network", "connection accepted")) {
            auto line = record->format();
            benchmark::DoNotOptimize(line);
        }
    }
}

BENCHMARK_CAPTURE(BM_LogRecord, FilteredDebug, Level::debug);
BENCHMARK_CAPTURE(BM_LogRecord, FormattedInfo, Level::info);

} // namespace
