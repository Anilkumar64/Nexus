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

## Worker CPU placement

A Linux thread has an **affinity mask**, the set of logical CPUs on which
it can run. A new worker inherits that set. By default Nexus leaves it
unchanged, so Linux can move the worker between allowed CPUs. Pinning a
worker narrows its set to one logical CPU. Other threads can still use it.

Use `ThreadPool::allowed_cpus()` to read the calling thread's current set
in ascending order. For example, if `taskset` restricts the process to
CPUs 2 and 5, the first available CPU is 2. This example pins worker 0
there and leaves worker 1 under normal Linux scheduling.

```cpp
#include <nexus/runtime/thread_pool.hpp>

#include <cstdio>
#include <optional>

int main() {
    using nexus::runtime::ThreadPool;
    const auto cpus = ThreadPool::allowed_cpus();
    ThreadPool pool({.worker_count = 2, .worker_cpus = {cpus.front(), std::nullopt}});
    const auto& workers = pool.worker_placements();
    for (std::size_t i = 0; i < workers.size(); ++i) {
        const auto& worker = workers[i];
        std::printf("Worker %zu started on CPU %d, allowed", i, worker.observed_cpu);
        for (int cpu : worker.effective_cpus) {
            std::printf(" %d", cpu);
        }
        std::printf(", error %d\n", worker.error.value());
    }
    return pool.submit_future([] { return 42; }).get() == 42 ? 0 : 1;
}
```

- Entries in `worker_cpus` follow launch order. Missing entries and
  `std::nullopt` keep the inherited mask. Multiple workers may share a CPU.
  Extra entries beyond the worker count are ignored with a diagnostic.
- Each [worker](../src/runtime/cpu_affinity.cpp) checks its own allowed
  set before changing affinity. An invalid CPU leaves the mask intact,
  prints the worker index and CPU to standard error and sets
  `error` to `std::errc::invalid_argument`. The worker keeps taking jobs.
  A failed Linux call also produces a diagnostic. A direct call to
  `allowed_cpus()` throws `std::system_error` if Linux cannot read the set.
- `worker_placements()` waits for every worker to finish its startup check.
  The pool owns the report, which remains available after `stop()`.
  `requested_cpu` is the optional input, `effective_cpus` is the mask
  read from Linux and `observed_cpu` is a startup sample from
  `sched_getcpu()`. An unavailable mask is empty and a failed sample is
  `-1`. For a later observation, call `sched_getcpu()` inside a job.
- Pinning controls where a worker runs. The shared queues still determine
  which worker takes each job.

## How a worker gets a job

1. `submit()` locks the queue, checks whether the pool is accepting work
   and moves the job to the tail of its priority queue. It unlocks before
   waking one worker.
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

Use `submit_future()` with a callable that takes no arguments or accepts a
`std::stop_token`. Capture other inputs in the lambda. The return type
determines the type of the future.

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
each slot occupies 64 bytes, so the default array uses 64 KiB. A job can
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

The pool preallocates one array of slots. Each slot has links to its
neighbors, so moving it between the free list and either FIFO takes
constant time. Both priorities share the capacity. Each dequeue frees
the front slot and wakes one waiting producer **before** the worker runs
the job. Here all four submissions use the default routine priority.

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

## Priority and cancellation

All submission calls take an optional second argument, `ThreadPool::Priority::routine`
or `ThreadPool::Priority::urgent`. FIFO applies within each priority in the
order that jobs enter the queue. An urgent job cannot interrupt a running job
or reserve space in a full queue.

When both queues have work, the pool takes up to `urgent_burst` urgent jobs
and then one routine job. The default limit is three. Zero throws
`std::invalid_argument`. The workers share a counter under the queue mutex,
so adding workers does not multiply the limit. If only one queue has work,
workers keep taking from it. With several workers the rule controls dequeue
order. Start and completion times can vary.

For example, pause the only worker, queue routine jobs 1, 2 and 3, then
urgent jobs 10 through 14. With `urgent_burst = 2` the dequeue order is
`10, 11, 1, 12, 13, 2, 14, 3`. Job 1 gets its turn even though three urgent
jobs remain.

### Cancel one waiting task

`submit_cancellable()` returns a ticket and a future. It has the same
submission errors as `submit_future()`. In this example the first job holds
the worker, so the controller can cancel the second job before it starts.

```cpp
#include <nexus/runtime/thread_pool.hpp>

#include <chrono>
#include <future>
#include <semaphore>

int main() {
    using namespace std::chrono_literals;
    using nexus::runtime::ThreadPool;
    std::binary_semaphore entered(0);
    std::binary_semaphore resume(0);
    ThreadPool pool({.worker_count = 1, .urgent_burst = 2});
    auto busy = pool.submit_future([&] {
        entered.release();
        resume.acquire();
    });
    entered.acquire();
    auto [ticket, result] = pool.submit_cancellable([] { return 42; }, ThreadPool::Priority::urgent);
    const bool cancelled = pool.cancel(ticket);
    const auto status = result.wait_for(0s);
    resume.release();
    busy.get();
    if (!cancelled || status != std::future_status::ready) {
        return 1;
    }
    try {
        (void)result.get();
    } catch (const ThreadPool::TaskCancelled&) {
        return 0;
    }
    return 1;
}
```

A worker and `cancel(ticket)` both claim the slot under the same mutex.
Only one can win.

- If cancellation wins, the pool unlinks the slot in constant time and
  wakes a waiting producer. It completes the packaged task with
  `ThreadPool::TaskCancelled` without running the task body. The future is
  ready when `cancel()` returns `true`. Cancellation leaves `rejected`
  unchanged because the pool accepted the task.
- Once a worker removes the job, `cancel()` returns `false`. The future
  receives the job's normal result or exception. A ticket also fails if
  it belongs to another pool, was used already or shutdown has begun.
  A unique submission ID keeps an old ticket from matching a reused slot.

The [task wrapper](../include/nexus/runtime/thread_pool.hpp) uses a
pointer to a stop token internally. A worker passes a valid pointer to
run the callable. Cancellation passes a null pointer. In that case the
wrapper throws `TaskCancelled` inside `std::packaged_task`, which stores
the exception for `get()`. The caller of `cancel()` receives a boolean.

## Shutdown and startup failure

`stop()` closes the queue under the same mutex that protects submission.
It wakes all blocked producers with `stopped`. Whichever caller closes
the queue first selects the shutdown mode. Every caller waits for all workers
to join.

| `ThreadPool::StopMode` | Jobs still queued | Jobs already taken by workers |
| --- | --- | --- |
| `drain` (default) | Run each accepted job once, with normal priority rules | Finish normally |
| `cancel_pending` | Skip the bodies and complete their futures with `TaskCancelled` | Finish normally |
| `cooperative` | Same cancellation as `cancel_pending` | Request stop through the task token and wait for return |

The two cancellation modes detach both queues while holding the lock.
Pending futures become ready outside the lock, before the controller
waits for running jobs. Plain jobs have no future to complete. In a drain,
individual cancellation closes along with admission. A later stop call
cannot switch a drain to cancellation.

To cooperate, check the token between units of work or register a
`std::stop_callback` to wake a blocking operation. This example simulates
a batch of 1,000 packets. The worker may finish the whole batch before
the controller requests stop.

```cpp
#include <nexus/runtime/thread_pool.hpp>

#include <cstdio>
#include <latch>
#include <stop_token>

int main() {
    using nexus::runtime::ThreadPool;
    std::latch started(1);
    ThreadPool pool(1);
    auto batch = pool.submit_future([&](const std::stop_token& stop) {
        started.count_down();
        int processed = 0;
        while (processed < 1000 && !stop.stop_requested()) {
            ++processed;
        }
        return processed;
    });
    started.wait();
    pool.stop(ThreadPool::StopMode::cooperative);
    std::printf("Processed %d packets\n", batch.get());
}
```

The task token is separate from each `std::jthread` token. Every shutdown
wakes idle workers through their thread tokens. Only cooperative shutdown
signals the task token. A running job can ignore the request and keep
going. This makes shutdown time depend on the job. Stop callbacks can
run synchronously on the controller thread, so keep them short and avoid
calling `stop()` from them.

The owner joins every thread without holding the queue mutex. Concurrent
and repeated calls use `std::call_once` to share that one shutdown.
Destruction defaults to draining. Stop and destroy the pool from an outside thread.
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

The [priority tests](../tests/runtime/priority_test.cpp) hold one worker
behind a semaphore to verify the exact order above. A separate test cancels
the middle of three urgent jobs and checks that a waiting producer takes
the freed slot while the worker remains paused. With four busy workers and
128 waiting jobs, cooperative shutdown signalled all four running tasks,
cancelled all 128 futures and ran zero queued bodies. A further race checks
every ticket against its future and invocation count.

The [affinity tests](../tests/runtime/worker_affinity_test.cpp) hold one
job on each worker so every pinned worker independently reports its CPU.
They also test mixed placement, invalid IDs and a child pool that inherits
a single CPU. The five tests plus the startup-failure test passed 50
shuffled runs each in Debug and TSan on three masks (`0-7`, `2,5` and
`6`). Valgrind found zero bytes in use at exit for the affinity tests.

All 73 project tests passed in Release and three times each in Debug,
ASan/UBSan with leak detection and TSan. The 34 runtime tests also passed
150 shuffled Debug runs and 50 shuffled TSan runs. In an earlier local
Linux check, the same four worker IDs were asleep in `futex_wait_queue`
before and after a 64-job batch. All four were gone after `stop()`.

```sh
cmake --preset tests && cmake --build --preset tests
ctest --preset tests -R '^(ThreadPool|BoundedQueue|TaskFuture|Priority|WorkerAffinity)\.' --timeout 30 --repeat until-fail:3
```

The [Linux CI guide](linux-ci.md) includes the sanitizer commands.

## Release measurements

### Default and pinned workers

The [placement benchmark](../benchmarks/thread_pool_benchmark.cpp) uses
up to four workers and submits one tiny numbered job per worker each
round. Each job writes one result and signals a semaphore. The controller
waits for all signals. A single worker may run several jobs in one round.
Construction, affinity setup and verification happen outside the timer.

`pinned:0` keeps the inherited mask. `pinned:1` assigns workers to the
first available logical CPUs in ascending order. The benchmark checks
each worker's mask and sampled CPU before recording a pinned result. A
failed pin reports a benchmark error. Each individual row includes
`allowed` and `startup` in launch order.

| Allowed CPUs | Workers | Linux default, µs/round | Pinned, µs/round | Pinned startup CPUs |
| --- | ---: | ---: | ---: | --- |
| 0–7 | 4 | 13.916 (12.295–16.765) | 15.846 (12.105–17.790) | 0, 1, 2, 3 |
| 2, 5 | 2 | 1.186 (0.923–1.756) | 9.800 (8.163–22.968) | 2, 5 |

Each cell gives the median and range of 18 repetition averages from two
Release runs. Each run randomly interleaved nine repetitions per mode.
The second run reversed the order of the two CPU masks. This machine
used an Intel Core i5-11320H, Ubuntu 22.04.5 and GCC 13.1 with CPU frequency
scaling enabled. The controller shared the allowed CPUs with the workers.

Across 18 repetitions with four workers the default startup samples
varied every time. The pinned samples were identical. Median time rose
13.9% with four workers and was 8.3 times as long on the two-CPU mask.
These tiny tasks include queueing, wakeups and completion signalling.
The results support keeping pinning optional for controlled experiments.

After timing, requesting CPU 8 with CPUs 0–7 allowed printed
`Nexus ThreadPool worker 0 requested CPU 8 outside its allowed set, keeping inherited affinity`.
The worker retained all eight CPUs and returned 42. Requesting CPU 0
under `taskset -c 2,5` likewise preserved CPUs 2 and 5. A separate syscall
trace verified that default and invalid requests made no
`sched_setaffinity` call. A simulated permission denial also preserved
the mask and the job result.

```sh
cmake --preset benchmarks && cmake --build --preset benchmarks
taskset --pid --cpu-list $$
./build/benchmarks/nexus-benchmarks --benchmark_filter='^BM_WorkerPlacement/' \
  --benchmark_min_time=0.25s --benchmark_repetitions=9 \
  --benchmark_enable_random_interleaving=true
./build/tests/nexus-tests --gtest_filter='WorkerAffinity.*'
```

To try a smaller set, prefix the benchmark or test executable with
`taskset -c 2,5` after substituting CPUs allowed on your host.

### Controller start time

The [controller benchmark](../benchmarks/thread_pool_benchmark.cpp)
pauses one worker, queues 32 routine counter increments and then submits
a controller task. The timer starts just before releasing the worker and
ends at the start of the controller task. Every round checks the number
of earlier increments and waits for all 32 to finish.

| Controller priority | Earlier increments | Median start delay (range) |
| --- | ---: | ---: |
| Routine | 32 | 4.546 µs (4.246–4.620) |
| Urgent | 0 | 1.908 µs (1.736–2.169) |

The urgent controller started **58% sooner** in this workload. These are
the median and range of nine randomly interleaved repetition averages,
each covering 5,000 rounds. The delay includes waking the worker. It
excludes time spent waiting for the running job to reach the gate.
Long-running jobs can still delay an urgent task.

### Cost for routine jobs

Nine paired runs alternated the order of the single FIFO build (`569d320`)
and this revision. Each round submits one or four tiny routine jobs to the
same number of workers and waits for their results. Times below are median
wall times per round with the range of repetition averages.

| Completion method | Jobs | Single FIFO | Two priorities |
| --- | ---: | ---: | ---: |
| Semaphore | 1 | 0.481 µs (0.408–0.575) | 0.464 µs (0.401–0.762) |
| Semaphore | 4 | 15.787 µs (12.805–31.002) | 14.404 µs (12.964–17.267) |
| Future | 1 | 4.842 µs (4.623–6.300) | 4.956 µs (4.667–6.351) |
| Future | 4 | 12.723 µs (11.493–19.868) | 12.957 µs (12.045–14.237) |

Future rounds took 2.3% longer with one job and 1.8% longer with four.
Semaphore medians fell by 3.4% and 8.8%. All four ranges overlap, so
these runs do not establish a consistent throughput change. The default
slot array grew from 40 to 64 KiB. Each slot adds two links and a 64-bit
ticket ID. Both queues draw from this one array.

Both experiments used an Intel Core i5-11320H with four cores and eight
hardware threads, Ubuntu 22.04.5, GCC 13.1, Release optimization and CPU
frequency scaling enabled. To repeat the current build's measurements, run

```sh
cmake --preset benchmarks && cmake --build --preset benchmarks
./build/benchmarks/nexus-benchmarks --benchmark_filter='^BM_ControllerStart/' \
  --benchmark_repetitions=9 --benchmark_enable_random_interleaving=true
./build/benchmarks/nexus-benchmarks --benchmark_filter='^BM_(ReuseWorkers|WorkerFutures)/' \
  --benchmark_repetitions=9 --benchmark_min_time=0.25s
```

### Cost of collecting results

The original [future benchmark](../benchmarks/thread_pool_benchmark.cpp)
on the single FIFO build submits one or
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
