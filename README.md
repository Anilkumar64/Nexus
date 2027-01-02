# NEXUS Core

NEXUS Core is the C++23 and Linux foundation for the NEXUS networking engine.

## Build and run

Use Linux with CMake 3.22 or newer, Ninja and a C++23 toolchain that provides
`std::jthread` and `std::move_only_function`. The examples and CI use GCC 13.
Run these commands from the repository root.

### Debug

```sh
cmake --preset debug && cmake --build --preset debug
./build/debug/nexus-core
```

### Release

```sh
cmake --preset release && cmake --build --preset release
./build/release/nexus-core
```

Both executables print `nexus-core` followed by the project version and exit
with status zero. Debug includes information for a debugger. Release enables
compiler optimizations.

### VS Code

Open the repository root in VS Code. Choose **Terminal → Run Task** and select
**NEXUS Debug** or **NEXUS Release**. **Ctrl+Shift+B** runs Debug by default.
The [tasks](.vscode/tasks.json) run the same command lines shown above.
Use the corresponding `./build/...` command in the integrated terminal to run
the program. The Microsoft C/C++ extension recognizes the `$gcc` problem matcher.

### How the build fits together

1. `cmake --preset debug` reads [CMakePresets.json](CMakePresets.json),
   selects Ninja and generates build instructions in `build/debug/`.
   Release has its own directory and compiler settings.
2. `cmake --build --preset debug` asks Ninja to compile and link the targets
   defined in [CMakeLists.txt](CMakeLists.txt). The shell's `&&` runs this
   step only if configuration succeeded.
3. The static library `nexus_core` implements [`nexus::version()`](src/version.cpp).
   CMake supplies the version from `project(... VERSION ...)` when compiling
   the library. [The executable](apps/main.cpp) includes the
   [public declaration](include/nexus/version.hpp) and links against the library.

### Rebuild or fix a missing compiler

To start Debug from scratch, remove only the generated `build/debug/`
directory and repeat the Debug commands above. Release stays intact.

If CMake reports a missing `CMAKE_CXX_COMPILER`, check `c++ --version` and
install a compiler with C++23 support if needed. CMake caches the compiler
path. With a fresh Debug directory, you can select an installed compiler
explicitly, for example with `CXX=g++ cmake --preset debug`, then run
`cmake --build --preset debug`. If Ninja is missing, install it and check
`ninja --version` in the same terminal that runs the build.

## Aligned storage

[`nexus::memory::AlignedBuffer`](include/nexus/memory/aligned_buffer.hpp)
owns raw storage with a requested byte alignment. See the
[ownership example, error rules and measurements](docs/aligned-buffer.md).

For equal-sized packet buffers, give each worker its own
[`FixedBufferPool`](include/nexus/memory/fixed_buffer_pool.hpp). It preallocates
the slots and returns `nullptr` when all are in use. See the
[free list example and burst measurements](docs/fixed-buffer-pool.md).

For temporary data that lasts one parser batch, give the worker a
[`BumpAllocator`](include/nexus/memory/bump_allocator.hpp). It can rewind a
nested parsing step or reclaim the whole batch with `reset()`. See the
[64-byte walkthrough and object lifetime rules](docs/bump-allocator.md).

Call `pool.snapshot()` or `arena.snapshot()` on the owning worker to compare
reserved space with live payload bytes, peak bytes, failed requests and
outstanding blocks. See [reading memory diagnostics](docs/allocation-stats.md)
for a worked example and the pool's shutdown report.

## Logging

[`Logger::make_record`](include/nexus/logging/log_record.hpp) captures the
timestamp, Linux thread ID, level, component and message on the calling
thread. The default INFO threshold drops DEBUG and accepts INFO, WARNING,
ERROR and CRITICAL. See the [text format and fixed-clock example](docs/log-records.md).

## Worker threads

[`nexus::runtime::ThreadPool`](include/nexus/runtime/thread_pool.hpp) starts
a fixed number of workers. They sleep when the queue is empty. The queue
holds up to 1,024 waiting jobs by default. Use `try_submit(job)` to detect a
full queue or `wait_submit(job)` to wait for space. A rejected job stays
with the caller. `stop()` wakes waiting producers, drains accepted work and
joins the workers. See the [three-slot example](docs/thread-pool.md#bounded-submission).

Use `submit_future(callable)` when the caller needs a return value or an
exception. The [future example](docs/thread-pool.md#collect-a-result-or-exception)
shows how to check readiness, collect a result and retry a rejected task.

Pass `ThreadPool::Priority::urgent` as the second argument to prioritize a
job. By default, workers take at most three urgent jobs in a row while
routine work waits. See [priority and cancellation](docs/thread-pool.md#priority-and-cancellation)
for per-task tickets, stop tokens and shutdown options.

Linux schedules workers freely within their inherited CPU set by default.
For controlled measurements, use [worker CPU placement](docs/thread-pool.md#worker-cpu-placement)
to pin selected workers and check where they started.

For a dedicated channel with one producer and one consumer, see the
[`SpscRing` prototype and throughput comparison](docs/spsc-ring.md).
The thread pool keeps its mutex queue for shared submissions.

## Correctness tests and benchmarks

Use **Terminal → Run Task** in VS Code or run the matching commands below.
Each preset downloads its own pinned dependency on first use. CMake checks
the archive against its SHA-512 digest in [CMakeLists.txt](CMakeLists.txt)
and reuses the extracted sources in that build directory. The ordinary
`debug` and `release` presets need neither dependency.

If needed, set `export CXX=g++` before configuring a fresh build directory.

### NEXUS Tests

```sh
cmake --preset tests && cmake --build --preset tests && ctest --preset tests
```

The `tests` preset inherits Debug and builds `nexus-tests` with GoogleTest
1.17.0. The [smoke test](tests/version_test.cpp) uses `EXPECT_STREQ` to
compare the characters returned by `nexus::version()` with the version in
`project()`. The [buffer tests](tests/memory/aligned_buffer_test.cpp) cover
alignment, ownership and error handling. The
[pool tests](tests/memory/fixed_buffer_pool_test.cpp) cover exhaustion, reuse,
invalid returns, allocation counts and shutdown diagnostics. The
[scratch tests](tests/memory/bump_allocator_test.cpp) cover padding, exact
capacity, failure, nested rewind and reset. Both suites check allocation
snapshots. The [packet batch tests](tests/packet_batch_test.cpp) verify
that all four allocator benchmarks use the same live blocks and payload
pattern. They also cover [cleanup after exceptions](docs/allocator-baseline.md#cleanup-after-exceptions)
alongside the [resource batch tests](tests/resource_batch_test.cpp).
The [thread pool tests](tests/runtime/thread_pool_test.cpp) cover
startup failure, worker reuse, exactly-once execution and shutdown. The
[queue tests](tests/runtime/bounded_queue_test.cpp) cover capacity, job
ownership, competing producers and wakeups. The
[future tests](tests/runtime/task_future_test.cpp) cover timeouts, exception
delivery, move-only values, void completion and retries. The
[priority tests](tests/runtime/priority_test.cpp) check FIFO order, routine
progress, cancellation races and shutdown with a full queue. The
[affinity tests](tests/runtime/worker_affinity_test.cpp) check CPU selection,
inherited limits and recovery from invalid requests. The
[ring tests](tests/runtime/spsc_ring_test.cpp) check wraparound, ownership
on rejection and a million sequence numbers in FIFO order.
CMake registers each test with CTest.
An assertion failure or an empty test list makes this CTest command return
a nonzero exit code.

After editing C++ files, rebuild with `cmake --build --preset tests` before
running `ctest --preset tests`. CTest runs the last compiled binary.

### NEXUS Benchmarks

```sh
cmake --preset benchmarks && cmake --build --preset benchmarks && ./build/benchmarks/nexus-benchmarks
```

The `benchmarks` preset inherits Release and builds a separate executable
with Google Benchmark 1.9.5. The [benchmark](benchmarks/version_benchmark.cpp)
calls `nexus::version()` once per iteration. `DoNotOptimize` tells the
compiler to keep the result available. The report shows elapsed time and
CPU time per iteration in nanoseconds, plus the iteration count.
The [allocation benchmarks](benchmarks/aligned_buffer_benchmark.cpp) compare
the buffer with direct allocation and deallocation through the same resource.
The [scratch benchmark](benchmarks/bump_allocator_benchmark.cpp) compares
64 allocations and one reset with 64 direct allocations and deallocations.

For a head-to-head comparison, run the [packet allocator baseline](docs/allocator-baseline.md).
It separates pool and arena setup from steady-state throughput and uses the
same 64-byte and 1,500-byte payloads for the pool, arena, `new`/`delete`
and `malloc`/`free`.

The [worker benchmark](benchmarks/thread_pool_benchmark.cpp) compares
reusing a pool with creating and joining a new thread for each job. It also
measures the cost of collecting [task results](docs/thread-pool.md#cost-of-collecting-results)
and [controller start time](docs/thread-pool.md#controller-start-time) with a routine backlog.
The [channel benchmark](benchmarks/spsc_ring_benchmark.cpp) sends the same
numbered jobs through an atomic ring, a mutex ring and the existing pool.

CTest runs only correctness tests. Timings have no pass/fail threshold.
See the [recorded test output and sample timing run](docs/test-and-benchmark-results.md).

## Where files belong

| Directory | Contents |
| --- | --- |
| `include/nexus/` | Public C++ headers that callers include as `<nexus/...>`. |
| `src/` | Library implementations and private headers. Mirror the public module names here. |
| `apps/` | Executable entry points, such as the runtime and client programs. |
| `tests/` | Unit, integration and stress tests, along with their fixtures. |
| `benchmarks/` | Performance benchmarks and the workloads they measure. |
| `configs/` | Shared defaults and example configuration files without secrets. |
| `scripts/` | Developer tools and automation for building, checking and running the project. |
| `docs/` | Design notes, architecture decisions and benchmark reports. |

Git tracks files, so empty directories contain a `.gitkeep` placeholder.
Remove it when you add the first real file to that directory.

## Repository and application build checks

Keep local build output in `build/` and runtime logs in `logs/`. Both checks
use Git to clone the current **committed** branch into a temporary directory.
They leave your working files and local build directories alone.

```sh
./scripts/check-checkout.sh
python3 tests/check_builds.py
```

The shell check verifies the layout and ignore rules. The build check uses
Python 3.7+ and its standard library to compare VS Code tasks with the commands
above, build both presets, check version output and exit status, rebuild
Debug after deleting its output, and verify the missing compiler diagnostic.

## Pull request checks

[Linux CI](.github/workflows/ci.yml) checks C++ formatting, runs clang-tidy,
builds Debug and Release, and runs CTest in three independent builds. The
ordinary test run, ASan with UBSan, and TSan each report their own result.
See [reproducing Linux CI](docs/linux-ci.md) for commands and the recorded
failure and recovery checks.
