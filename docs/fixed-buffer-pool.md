# NEX-02 fixed buffer pool

Create one [pool](../include/nexus/memory/fixed_buffer_pool.hpp) per worker
before the packet loop. That worker constructs, uses and destroys it on the
same thread. Borrowing, returning and reading counters require no locks.
If you supply a `std::pmr::memory_resource`, it must outlive the pool.

```cpp
#include <nexus/memory/fixed_buffer_pool.hpp>

#include <exception>

void receive_one(nexus::memory::FixedBufferPool& pool) {
    auto* packet = pool.try_borrow();
    if (packet == nullptr) {
        return; // No free slots. The worker can pause receiving here.
    }
    packet[0] = std::byte{0x42};
    if (!pool.release(packet)) {
        std::terminate(); // A programming error in this example.
    }
}

int main() {
    nexus::memory::FixedBufferPool pool({.capacity = 64, .slot_size = 1500, .alignment = 64});
    receive_one(pool);
}
```

Each loan provides `slot_size()` writable bytes. Contents are uninitialized
or left over from earlier use. Return the original pointer exactly once,
before the pool is destroyed. Stop using the pointer as soon as you return it.
A stale pointer has the same address as a later loan of that slot, so the pool
cannot distinguish them.

Call `pool.snapshot()` before worker shutdown to check `outstanding_blocks`.
If any loans remain when the pool is destroyed, it prints their zero-based
slot indexes to standard error. See [reading memory diagnostics](allocation-stats.md).

## How the free list works

The [implementation](../src/memory/fixed_buffer_pool.cpp) allocates an
`AlignedBuffer` for the payloads and a separate array of indexes for the
free list. Each index points to the next free slot. Borrowing removes the
head and marks that entry as borrowed. Returning a slot puts it back at
the head. Here is the sequence for three slots.

```text
Operation          Free list            In use
Construct          0 -> 1 -> 2          none
Borrow 0 and 1     2                    0, 1
Borrow 2           empty                0, 1, 2
Borrow again       empty                0, 1, 2   (returns nullptr)
Return 1           1                    0, 2
Borrow again       empty                0, 1, 2   (same address for 1)
```

Construction takes O(capacity) time. Both `try_borrow()` and `release()`
take O(1) time and perform no allocations. In Debug and Release, `release()`
returns `false` for null, foreign, interior or already returned pointers.
These failures leave the list and `available()` unchanged.

For 1,500-byte payloads with 64-byte alignment, the distance between slot
starts is 1,536 bytes. Each slot has 36 bytes of padding. With 64 slots,
the backing block uses 98,304 bytes, plus 512 bytes for 64 indexes on a
64-bit machine. The worker can write the entire payload without changing
the free list.

Capacity and slot size must be positive. Alignment must be a power of two
within `PTRDIFF_MAX`. Invalid dimensions throw `std::invalid_argument`.
The constructor checks padding and both allocation sizes before multiplying.
Oversized requests throw `std::length_error`. Allocation failure propagates
`std::bad_alloc` and releases any storage already acquired.

## Verification

The [pool tests](../tests/memory/fixed_buffer_pool_test.cpp) fill 64 distinct
slots, observe `nullptr` on request 65, release one slot and borrow that exact
address again. The test repeats 128 rounds, changing which slot it returns.
A counting resource reported two allocations during setup, zero additional
allocations during the rounds and two releases at destruction.

When the pool was introduced, all 14 project tests passed three consecutive
times in Debug, ASan/UBSan and TSan. All five original pool tests also
passed in Release. See the [diagnostics results](allocation-stats.md) for
the subsequent snapshot and shutdown checks.

```sh
cmake --preset tests && cmake --build --preset tests
ctest --preset tests -R '^FixedBufferPool\.' --repeat until-fail:3
```

The [Linux CI guide](linux-ci.md) includes the sanitizer commands.

## Release measurements

One [benchmark iteration](../benchmarks/fixed_buffer_pool_benchmark.cpp)
acquires 64 buffers of 1,500 bytes at 64-byte alignment, then returns all 64.
The comparison uses direct allocation and deallocation through
`std::pmr::new_delete_resource()`. Both loops exclude payload writes, network
I/O and pool construction.

| Method | Median CPU time per burst | CPU time per pair (burst divided by 64) |
| --- | ---: | ---: |
| FixedBufferPool | 273 ns | 4.26 ns |
| Direct resource | 7,354 ns | 114.91 ns |

The pool used about 1/27 of the CPU time in this local measurement of buffer
management. Results are medians of nine interleaved repetitions with GCC 13.1
on an Intel Core i5-11320H. CPU frequency scaling was enabled.

```sh
cmake --preset benchmarks && cmake --build --preset benchmarks
./build/benchmarks/nexus-benchmarks --benchmark_filter='^BM_(Pool|DirectResource)Burst$' \
  --benchmark_repetitions=9 --benchmark_min_time=0.25s \
  --benchmark_enable_random_interleaving=true --benchmark_report_aggregates_only=true
```
