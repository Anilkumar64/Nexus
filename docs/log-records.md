# NEX-04 log records

A [`Logger`](../include/nexus/logging/log_record.hpp) has an inclusive minimum
level. At INFO, a DEBUG event returns `std::nullopt` before the logger reads
the clock, looks up the thread ID or copies the text. INFO, WARNING, ERROR and
CRITICAL each produce a record.

## Try a fixed clock

```cpp
#include <nexus/logging/log_record.hpp>

#include <chrono>
#include <iostream>

int main() {
    using namespace std::chrono;
    using nexus::logging::Level;
    const nexus::logging::Logger logger(Level::info, [] {
        return sys_days{2024y / February / 29} + 12h + 34min + 56s + 7ms;
    });

    if (auto record = logger.make_record(Level::info, "network", "connected")) {
        std::cout << record->format() << '\n';
    }
}
```

For a caller with Linux thread ID 42, the example prints

```text
2024-02-29T12:34:56.007Z INFO tid=42 component="network" message="connected"
```

Omit the clock argument to read the system clock. A record captures the
caller's Linux thread ID and owns its component and message. A different
thread can format it later, even after the caller exits. If several threads
share a logger, any custom clock must support concurrent calls.

`format()` prints UTC with milliseconds rounded down and leaves the final
newline to the caller. In both quoted fields it escapes `"`, `\`, newline,
carriage return and tab as `\"`, `\\`, `\n`, `\r` and `\t`. Other ASCII control
bytes use `\xHH` with two uppercase hexadecimal digits.

## Checks and cost

The [tests](../tests/logging/log_record_test.cpp) check all five levels at
INFO, exact text, escaped input and records that outlive the worker.

```sh
cmake --preset tests && cmake --build --preset tests
ctest --preset tests -R '^LogRecord\.'
cmake --preset benchmarks && cmake --build --preset benchmarks
taskset -c 1 ./build/benchmarks/nexus-benchmarks --benchmark_filter='^BM_LogRecord' \
  --benchmark_min_time=0.25s --benchmark_repetitions=9 --benchmark_enable_random_interleaving=true
```

Choose a CPU allowed by `taskset -cp $$`. The [benchmark](../benchmarks/log_record_benchmark.cpp)
uses the system clock, component `network`, message `connection accepted`
and an INFO threshold. Each iteration handles one event without output I/O.

| Event | Median CPU time (min–max) | Median elapsed time (min–max) |
| --- | ---: | ---: |
| DEBUG filtered | 5.02 ns (3.45–5.33) | 6.30 ns (3.45–11.15) |
| INFO captured and formatted | 1.45 µs (0.85–1.51) | 1.74 µs (0.85–4.12) |

These are 18 samples per case from two runs of nine repetitions on CPU 1
of an Intel Core i5-11320H, Ubuntu 22.04.5, GCC 13.1, Release `-O3 -DNDEBUG`.
CPU scaling and other work on the host contributed to timing noise.
