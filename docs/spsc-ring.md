# NEX-03 dedicated channel experiment

Keep the [thread pool](thread-pool.md) on its mutex queue. Use the
[`SpscRing<T, N>` prototype](../include/nexus/runtime/spsc_ring.hpp) only when
one producer calls `try_push` and one consumer calls `try_pop`. Two producers
could both choose the same slot before either publishes it. Two consumers
could both try to move the same value.

## What happens at the boundary

This example steps through both roles on one thread. With capacity two,
the ring uses three physical slots. After pushing 10 and 20, the next write
would wrap to the read position. That means full. Once 10 is removed, 30
can go into the last slot and the write index wraps to zero.

```cpp
#include <nexus/runtime/spsc_ring.hpp>

int main() {
    nexus::runtime::SpscRing<int, 2> ring;
    if (!ring.try_push(10) || !ring.try_push(20)) {
        return 1;
    }
    if (ring.try_push(30)) { // Both usable slots are occupied.
        return 1;
    }
    const auto first = ring.try_pop(); // Frees one slot.
    if (!ring.try_push(30)) {          // The write index wraps to zero.
        return 1;
    }
    const auto second = ring.try_pop();
    const auto third = ring.try_pop();
    const auto empty = ring.try_pop();
    return first == 10 && second == 20 && third == 30 && !empty ? 0 : 1;
}
```

The spare slot makes `read == write` mean empty and `next(write) == read`
mean full, even at capacity one. A full push returns `false` before moving
the argument. An empty pop returns `std::nullopt`, so zero is valid data.
Both calls return immediately on full or empty. The caller decides when to retry.

The ring holds its storage inline. Values must support nonthrowing move
construction and destruction. If construction on push throws, the write
index stays put. Stop and join both users before destroying the ring.
The remaining occupied slots destroy their values automatically.

## Why ordering matters in both directions

Each thread is the only writer of its own index, so it can load that index
with `relaxed` ordering. The other index protects access to the slot.

1. The producer constructs the value, then stores the next write index with
   `release`. The consumer loads that index with `acquire` before reading the
   value. Seeing the publication makes the completed construction visible.
2. The consumer moves the value out and destroys the moved-from object,
   then stores the next read index with `release`. The producer loads that
   index with `acquire` before reclaiming space. It can safely reuse the slot
   once it sees that the consumer has finished with it.

The [million-item test](../tests/runtime/spsc_ring_test.cpp) checks every
integer from 0 through 999,999 in order and verifies the ring ends empty.
It records `indices_lock_free` in GoogleTest XML. Both `std::atomic<std::size_t>`
indices reported **lock-free** on this x86-64 host. Check `ring.is_lock_free()`
on each target. This result covers the indices only. Payload operations can
do arbitrary work.

## Throughput

The [Release benchmark](../benchmarks/spsc_ring_benchmark.cpp) sends
1,000,000 numbered `ThreadPool::Job` objects through 1,024 usable slots per
run. One pinned producer retries after yielding on full. One pinned consumer
checks every ID against the next expected ID. A final FIFO marker collects
the count and order check. Timing includes job creation, transfer, execution
and completion, with worker creation and placement checks outside the timer.

Both rings store the same optional jobs and yield on empty. The mutex ring
locks around each push and pop. The pool case sends every routine job through
`ThreadPool::try_submit` to one worker, including queue accounting, scheduling
and wakeups. Use the two rings to compare synchronization costs and the pool
case to see the cost of the full dispatch path.

Values are **million jobs per second**, median (min–max) of nine randomly
interleaved repetitions per case. All 54 runs passed the sequence check.

| Worker placement | Atomic ring | Mutex ring | Existing pool |
| --- | ---: | ---: | ---: |
| CPUs 0 and 1, separate cores | 25.41 (24.83–25.88) | 6.15 (5.07–6.26) | 2.28 (1.93–2.43) |
| CPUs 0 and 4, same physical core | 67.85 (65.33–68.13) | 6.68 (6.54–6.75) | 3.66 (3.58–3.72) |

Measured on an Intel Core i5-11320H, Ubuntu 22.04.5, Linux 6.8.0-149-generic,
GCC 13.1, C++23, `-O3 -DNDEBUG`, Google Benchmark 1.9.5. CPU scaling was enabled.

On separate cores the atomic ring delivered **4.13×** the mutex ring's
median throughput. Sharing a core changed the result substantially. These
tiny jobs keep the channel busy. A polling consumer still uses CPU when
idle, while a pool worker can sleep. Measure idle CPU use and latency with
real packet bursts before adopting the ring for a dedicated channel.

## Reproduce

```sh
cmake --preset tests && cmake --build --preset tests
ctest --preset tests -R '^SpscRing\.'
./build/tests/nexus-tests --gtest_filter='SpscRing.*' --gtest_output=xml:build/ring.xml
grep indices_lock_free build/ring.xml

cmake --preset benchmarks && cmake --build --preset benchmarks
taskset -cp $$
lscpu -e=CPU,CORE,SOCKET,ONLINE
```

Choose two IDs in your allowed set. The benchmark pins the producer to the
lowest allowed CPU and the consumer to the second, sharing the first if only
one is available. It checks both effective masks and startup CPUs.

```sh
taskset -c 0,1 ./build/benchmarks/nexus-benchmarks \
  --benchmark_filter='^BM_SequenceTransfer' --benchmark_repetitions=9 \
  --benchmark_enable_random_interleaving=true
```

Read `items_per_second`, which uses elapsed wall time. The CPU column
measures the coordinating thread. Timing has no pass threshold.
