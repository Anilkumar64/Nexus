# NEX-02 memory diagnostics

Call `snapshot()` on the worker that owns the pool or arena. It returns a
copy of [`AllocationStats`](../include/nexus/memory/allocation_stats.hpp)
in constant time without allocating. Later operations leave that copy
unchanged. A separate monitoring thread can read a copy after the worker
passes it through a synchronized channel.

| Field | What it measures |
| --- | --- |
| `reserved_bytes` | Size of the backing block including padding. Excludes the pool's free list and object metadata. |
| `current_bytes` | Sum of live payload sizes. Each borrowed pool slot counts at its full slot size. |
| `peak_bytes` | Highest `current_bytes` since construction. |
| `failed_requests` | Number of `try_borrow()` or `try_allocate()` calls that returned `nullptr`, including invalid allocation requests. |
| `outstanding_blocks` | Borrowed pool slots or individual arena allocations that are still live. |

Invalid returns and rejected rewinds leave all five fields unchanged.
Each instance keeps its own peak and failure history until destruction.

## Investigate an outstanding loan

Two 1,500-byte slots aligned to 64 bytes reserve 3,072 bytes. The pool
keeps that space even after the worker returns both slots. Compare
`outstanding_blocks` at the same point in successive batches to spot loans
that survive longer than expected.

| Operation | Reserved bytes | Current bytes | Peak bytes | Failed requests | Outstanding blocks |
| --- | ---: | ---: | ---: | ---: | ---: |
| Construct | 3,072 | 0 | 0 | 0 | 0 |
| Borrow twice | 3,072 | 3,000 | 3,000 | 0 | 2 |
| Try twice more while full | 3,072 | 3,000 | 3,000 | 2 | 2 |
| Return the first slot and take a snapshot | 3,072 | 1,500 | 3,000 | 2 | 1 |
| Return the second slot | 3,072 | 0 | 3,000 | 2 | 0 |

The [pool test](../tests/memory/fixed_buffer_pool_test.cpp) runs this
sequence and checks that the earlier snapshot still shows one loan.

```cpp
#include <nexus/memory/fixed_buffer_pool.hpp>

int main() {
    nexus::memory::FixedBufferPool pool({.capacity = 2, .slot_size = 1500, .alignment = 64});
    auto* packet = pool.try_borrow();
    if (packet == nullptr) {
        return 1;
    }
    const auto held = pool.snapshot();
    if (!pool.release(packet)) {
        return 1;
    }
    const auto returned = pool.snapshot();
    return held.outstanding_blocks == 1 && returned.outstanding_blocks == 0 ? 0 : 1;
}
```

If the pool is destroyed with loans outstanding, it writes their zero-based
indexes to standard error before freeing the backing storage. For example,
the shutdown test borrows three 65-byte slots and returns only slot 1.

```text
Nexus FixedBufferPool shutdown outstanding_blocks=2 current_bytes=130 unreturned_slots=0,2
```

A clean shutdown is silent. Only a pool with outstanding loans scans its
slot indexes at destruction.

## Explain a full arena with only 40 live bytes

In a 64-byte arena, request 3 bytes aligned to 1, 5 aligned to 8 and 32
aligned to 32. The [arena test](../tests/memory/bump_allocator_test.cpp)
checks that `used()` is 64 and `snapshot().current_bytes` is 40. Alignment
consumed the other 24 bytes. Use `remaining()` to check space before padding
for the next request.

Rewinding the third request brings the cursor back to 13, with 8 live bytes
in two blocks. Resetting the batch clears both live counts and the cursor.
The 64-byte reservation, 40-byte peak and any failed requests survive.

## Reproduce the checks

```sh
cmake --preset tests && cmake --build --preset tests
ctest --preset tests -R '^(FixedBufferPool|BumpAllocator)\.(Snapshot|Shutdown)' --repeat until-fail:3
```

All 25 tests passed in Release and three times each in Debug, ASan/UBSan
with leak detection and TSan. See the [Linux CI guide](linux-ci.md).

## Cost of maintaining the counters

Median CPU time for the same Release benchmarks before and after adding
counters, with the baseline at commit `2a5ecfa`. The timed loops exclude
snapshot reads, shutdown, setup, payload writes and network I/O.

| Work per iteration | Before | With counters | Change |
| --- | ---: | ---: | ---: |
| [64 borrows and 64 returns](../benchmarks/fixed_buffer_pool_benchmark.cpp) | 280.5 ns | 300.2 ns | +7.0% |
| [64 scratch allocations and one reset](../benchmarks/bump_allocator_benchmark.cpp) | 291.1 ns | 311.9 ns | +7.1% |

The two builds ran in alternating order for nine rounds on logical CPU 2
of an Intel Core i5-11320H, using GCC 13.1 on Linux with frequency scaling
enabled. To measure one revision, run these commands from its checkout.

```sh
cmake --preset benchmarks && cmake --build --preset benchmarks
taskset --cpu-list 2 ./build/benchmarks/nexus-benchmarks \
  --benchmark_filter='^BM_(PoolBurst|BumpBatch)$' --benchmark_min_time=0.25s
```

On this 64-bit build, `sizeof(FixedBufferPool)` grew from 96 to 112 bytes,
`sizeof(BumpAllocator)` from 56 to 88 and `sizeof(BumpAllocator::Checkpoint)`
from 32 to 48. Backing block sizes and free-list storage stayed the same.
