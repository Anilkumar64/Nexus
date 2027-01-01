# NEX-03 reusable workers

Create a [`ThreadPool`](../include/nexus/runtime/thread_pool.hpp) once and
submit jobs throughout its lifetime. With one worker, all jobs run on the
same thread. With four workers, up to four jobs can run at once.

```cpp
#include <nexus/runtime/thread_pool.hpp>

#include <array>
#include <cstdio>

int main() {
    std::array<int, 8> results{};
    nexus::runtime::ThreadPool pool(4);
    for (std::size_t id = 0; id < results.size(); ++id) {
        if (!pool.submit([&results, id] { results[id] = static_cast<int>(id + 1); })) {
            return 1;
        }
    }
    pool.stop();
    for (int result : results) {
        std::printf("%d ", result);
    }
    std::puts("");
}
```

Each lambda copies its own `id` and writes to a different array element.
The array outlives the pool. Once `stop()` returns, the owner can read all
eight results. The output is `1 2 3 4 5 6 7 8` even if job 7 finishes first.

## How a worker gets a job

1. `submit()` locks the queue, checks whether the pool is accepting work
   and moves the job into a FIFO queue. It unlocks before waking one worker.
2. Each [worker](../src/runtime/thread_pool.cpp) waits on a
   `std::condition_variable_any` with its `std::jthread` stop token. Waiting
   releases the queue mutex while the worker sleeps. The worker checks the
   queue again after waking, so a wakeup alone cannot run a job twice.
3. A worker removes one job while holding the mutex. It unlocks before
   invoking that job, so other workers can take jobs at the same time.
   The worker then goes back to the queue.

If a plain `submit()` job throws, the worker reports the exception to
standard error and continues without retrying the job. For work submitted
with `submit_future()`, the caller receives the exception through `get()`.

## Collect a result or exception

Use `submit_future()` with a callable that takes no arguments. Capture any
inputs in the lambda. The return type determines the type of the future.

```cpp
#include <nexus/runtime/thread_pool.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <future>
#include <stdexcept>

int main() {
    using namespace std::chrono_literals;
    nexus::runtime::ThreadPool pool(1);
    std::array<std::future<int>, 3> results{
        pool.submit_future([] { return 11; }),
        pool.submit_future([]() -> int { throw std::domain_error("invalid packet"); }),
        pool.submit_future([] { return 33; }),
    };

    for (auto& result : results) {
        if (result.wait_for(5s) != std::future_status::ready) {
            return 1;
        }
        try {
            std::printf("%d\n", result.get());
        } catch (const std::domain_error& error) {
            std::puts(error.what());
        }
    }
}
```

This prints `11`, `invalid packet` and `33` on separate lines. One worker
handles all three jobs. A `std::packaged_task` holds the callable and shares
its result with the caller's `std::future`. The queue stores the packaged
task directly in a move-only job. If the callable throws, the packaged
task stores the exception and the worker can take its next job immediately.

- `wait_for()` reports readiness for both success and failure. A timeout
  leaves the job running or queued. Pool destruction still waits for it.
- Call `get()` once. It returns the value, transfers a move-only result such
  as a `std::unique_ptr`, or rethrows the original exception. For
  `std::future<void>`, a normal return confirms completion.
- Collect results outside the pool when the same pool must run the work.
  A single worker that waits on a job queued behind itself can deadlock.

### Retry a task when the queue is full

`submit_future()` tries to enqueue immediately. A full or stopped queue
throws `std::system_error` at submission with `std::errc::resource_unavailable_try_again`
or `std::errc::operation_canceled`, respectively. A null function pointer
or empty `ThreadPool::Job` throws `std::invalid_argument` before enqueueing.

The convenience call packages the callable before checking queue space,
so it can consume moved captures even on rejection. For retryable work,
prepare a named task once. The caller retains both its job and its original
future if the queue rejects the first attempt.

```cpp
#include <nexus/runtime/thread_pool.hpp>

#include <chrono>
#include <future>
#include <memory>

int main() {
    using namespace std::chrono_literals;
    using nexus::runtime::ThreadPool;
    using Result = ThreadPool::SubmitResult;
    ThreadPool pool(1);
    auto task = ThreadPool::make_task([] { return std::make_unique<int>(42); });
    auto status = pool.try_submit(task.job);
    if (status == Result::full) {
        status = pool.wait_submit(task.job);
    }
    if (status != Result::accepted || task.future.wait_for(5s) != std::future_status::ready) {
        return 1;
    }
    auto value = task.future.get();
    return *value == 42 ? 0 : 1;
}
```

## Bounded submission

`ThreadPool pool(4)` reserves 1,024 queue slots by default. Set
`queue_capacity` to a positive number to choose a different limit. The
limit counts waiting jobs. With one worker and three slots, the pool can
hold one running job and three waiting jobs. On the measured 64-bit build
each slot occupies 40 bytes, so the default array uses 40 KiB. A job can
capture data of arbitrary size, so the slot count alone cannot bound total
process memory.

Keep a named `ThreadPool::Job` when you need to retry. This example lets
an external producer wait if the queue is full.

```cpp
#include <nexus/runtime/thread_pool.hpp>

#include <memory>

int main() {
    using nexus::runtime::ThreadPool;
    using Result = ThreadPool::SubmitResult;
    int value = 0;
    ThreadPool pool({.worker_count = 1, .queue_capacity = 3});
    ThreadPool::Job job = [data = std::make_unique<int>(42), &value] { value = *data; };
    auto result = pool.try_submit(job);
    if (result == Result::full) {
        result = pool.wait_submit(job);
    }
    pool.stop();
    return result == Result::accepted && value == 42 ? 0 : 1;
}
```

| Result | What happens to the job |
| --- | --- |
| `accepted` | The pool takes the callable. The caller's job becomes empty. |
| `full` | All queue slots are in use. The caller keeps the job and can retry. |
| `stopped` | Shutdown has started. The caller keeps the job. |
| `empty_job` | The supplied job has no callable. |

`try_submit()` takes the queue mutex briefly and never waits for a free
slot. The original `submit()` has the same behavior and returns `true`
only for acceptance. A temporary lambda is destroyed at the end of the
call expression on rejection. Keep the named job above to retain its captures.

`wait_submit()` sleeps until space opens or shutdown begins. A worker of
the same pool gets `full` immediately if the queue is full. Otherwise all
workers could block trying to add more work, leaving nobody to dequeue it.

### Follow a three-slot queue

The pool preallocates a circular array. It checks capacity and transfers
ownership under one mutex. Each dequeue frees the front slot and wakes
one waiting producer **before** the worker runs the job.

| Operation | FIFO order | Depth | Rejected attempts |
| --- | --- | ---: | ---: |
| Hold the worker on an earlier job | Empty | 0 | 0 |
| Submit jobs 1, 2 and 3 | 1, 2, 3 | 3 | 0 |
| Try job 4 | 1, 2, 3 | 3 | 1 |
| Wait with job 4, then dequeue job 1 | 2, 3 | 2 | 1 |
| Accept job 4 while job 1 is running | 2, 3, 4 | 3 | 1 |

`queue_stats()` returns a consistent copy of `capacity`, `depth`,
`peak_depth`, `waiting_producers` and `rejected`. Every unsuccessful
submission increments `rejected` once, including empty or stopped requests.
Waiting for space does not increment the count. A later successful retry
leaves the earlier rejection in the count.

## Shutdown and startup failure

`stop()` closes the queue under the same mutex that protects submission.
It wakes all blocked producers with `stopped` before joining workers.
The owner requests stop on every worker. The stop token wakes idle
workers. The wait predicate remains true while the queue contains jobs,
so workers keep taking accepted work until the queue is empty.

The owner joins every thread without holding the queue mutex. Concurrent
and repeated calls use `std::call_once` to share that one shutdown.
Destruction also drains and joins. Jobs must eventually return because
shutdown waits for them. Stop and destroy the pool from an outside thread.
A worker calling `stop()` on its own pool gets `std::logic_error` to prevent
a self-join. If producers may be waiting, call `stop()`, join those
producer threads, then destroy the pool.

Requesting zero workers throws `std::invalid_argument`. The constructor stores workers
in a vector declared last in the class. If a launch throws, C++ destroys
that vector first. Each existing `std::jthread` requests stop and joins
while the queue and condition variable are still alive. The constructor
then propagates the launch error. The optional worker factory lets tests
fail the third launch after two real threads have started.

## Verification

The [tests](../tests/runtime/thread_pool_test.cpp) submit 1,024 numbered
jobs with one worker and again with four. A separate counter for each ID
detects duplicates even if another ID is missing. Other checks hold four
workers concurrently, queue work behind a blocked job, race submission
against two callers of `stop()` and verify cleanup on startup failure.

The [queue tests](../tests/runtime/bounded_queue_test.cpp) run the three-slot
sequence above. Four competing producers also made 256 attempts with the
worker paused. Exactly three jobs entered the queue and 253 were rejected.
Another test woke two waiting producers during shutdown while the only
worker was still occupied.

The [future tests](../tests/runtime/task_future_test.cpp) wait up to five
seconds for each of three jobs on one worker. They check the thread IDs,
the two successful values and the exact exception type and message. Other
tests cover a move-only capture and result, void work, timeout, invalid
callables, a full queue followed by retry and a stopped pool.

All 51 project tests passed in Release and three times each in Debug,
ASan/UBSan with leak detection and TSan. The 20 runtime tests also passed
150 shuffled Debug runs and 50 shuffled TSan runs. In a local Linux check,
the same four worker IDs were asleep in `futex_wait_queue` before and after
a 64-job batch. All four were gone after `stop()`.

```sh
cmake --preset tests && cmake --build --preset tests
ctest --preset tests -R '^(ThreadPool|BoundedQueue|TaskFuture)\.' --timeout 30 --repeat until-fail:3
```

The [Linux CI guide](linux-ci.md) includes the sanitizer commands.

## Release measurements

### Cost of collecting results

The [benchmark](../benchmarks/thread_pool_benchmark.cpp) submits one or
four tiny numbered jobs per round to a pool with the same number of workers.
The existing comparison writes each number directly to an array and
signals a semaphore. The future path packages each job, submits the whole
round and calls `get()` on each future to fill the same array. Both paths
wait for completion. Pool construction and shutdown are outside the timer.

| Jobs per round | Array and semaphore | Packaged task and future |
| ---: | ---: | ---: |
| 1 | 0.497 µs (0.389–0.562) | 5.892 µs (4.948–6.592) |
| 4 | 15.759 µs (14.619–19.764) | 14.287 µs (13.865–16.511) |

These are median wall times and the range of nine randomly interleaved
Release repetitions on an Intel Core i5-11320H with GCC 13.1 and frequency
scaling enabled. Collecting a future added about 5.4 µs for one tiny job.
The four-job ranges overlap. These measurements include successful result
collection and scheduling. They exclude thrown exceptions.

```sh
cmake --preset benchmarks && cmake --build --preset benchmarks
./build/benchmarks/nexus-benchmarks --benchmark_filter='^BM_(ReuseWorkers|WorkerFutures)/' \
  --benchmark_repetitions=9 --benchmark_min_time=0.25s \
  --benchmark_enable_random_interleaving=true --benchmark_display_aggregates_only=true
```

### Cost of the queue bound

Nine paired Release runs alternated the execution order of the unbounded
revision (`4dab1d7`) and the bounded queue. The [benchmark](../benchmarks/thread_pool_benchmark.cpp)
uses the same tiny jobs in both builds. Times are median elapsed time per
round with the fastest and slowest repetition averages in parentheses.

| Jobs per round | Unbounded | Bounded, 1,024 slots |
| ---: | ---: | ---: |
| 1 | 0.466 µs (0.386–0.522) | 0.443 µs (0.407–0.490) |
| 4 | 13.100 µs (12.770–13.700) | 12.973 µs (12.448–14.011) |

Both ranges overlap. The small differences in medians give little evidence
of a throughput change. With a paused worker and three occupied slots,
`try_submit()` returned `full` in **13.5 ns** per attempt (13.3–14.4 ns).
That loop retries one prebuilt job with a single producer. It excludes
job construction, waiting for space and draining the queue.

These runs used GCC 13.1 on an Intel Core i5-11320H with frequency scaling
enabled. Run the following command on the current revision to repeat the
bounded measurements.

```sh
cmake --preset benchmarks && cmake --build --preset benchmarks
./build/benchmarks/nexus-benchmarks --benchmark_filter='^BM_(ReuseWorkers|FullQueue)/' \
  --benchmark_repetitions=9 --benchmark_min_time=0.25s --benchmark_display_aggregates_only=true
```

### Original worker reuse baseline

The [benchmark](../benchmarks/thread_pool_benchmark.cpp) submits one or
four tiny jobs per round. Each job writes its number to its own array slot
and signals completion. Both paths wait for all jobs. The pool lives across
rounds, with construction and final shutdown outside the timed loop. The
comparison creates and joins a fresh `std::jthread` for every job.

| Jobs per round | Reused workers, median (range) | Fresh threads, median (range) |
| ---: | ---: | ---: |
| 1 | 0.528 µs (0.448–0.560) | 19.441 µs (17.381–26.491) |
| 4 | 13.216 µs (12.577–15.004) | 59.191 µs (47.284–77.359) |

These are wall times per round across nine randomly interleaved Release
repetitions on an Intel Core i5-11320H with four cores and eight hardware
threads, Ubuntu 22.04.5 and GCC 13.1. CPU frequency scaling was enabled.
The four-worker pool completed fewer jobs per second than the one-worker
pool on this tiny workload. These numbers include queueing, scheduling
and completion signaling. Larger jobs can change the result.

```sh
cmake --preset benchmarks && cmake --build --preset benchmarks
./build/benchmarks/nexus-benchmarks --benchmark_filter='^BM_(ReuseWorkers|FreshThreads)/' \
  --benchmark_repetitions=9 --benchmark_min_time=0.25s \
  --benchmark_enable_random_interleaving=true --benchmark_display_aggregates_only=true
```
