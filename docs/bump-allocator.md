# NEX-02 batch scratch storage

Create one [`BumpAllocator`](../include/nexus/memory/bump_allocator.hpp) per
worker before its packet loop. Each request advances a byte offset called
the **cursor**. At the end of each batch, including error paths, call
`reset()` to move the cursor back to zero. The worker can reuse the same
block immediately.

## Follow a 64-byte batch

The first byte is 64-byte aligned. After a 3-byte header, the next address
aligned to 8 bytes is at offset 8. The allocator skips 5 bytes to get there.

| Request | Start offset | Padding | Cursor after allocation |
| --- | ---: | ---: | ---: |
| 3 bytes aligned to 1 | 0 | 0 | 3 |
| 5 bytes aligned to 8 | 8 | 5 | 13 |
| 16 bytes aligned to 16 | 16 | 3 | 32 |
| 32 bytes aligned to 32 | 32 | 0 | 64 |

The 56 payload bytes and 8 padding bytes fill the block exactly.
`used()` counts both. `remaining()` counts all bytes after the cursor,
including any padding a future request might need.

The [implementation](../src/memory/bump_allocator.cpp) calls `std::align`
on a local copy of the next address and remaining space. This also handles
alignments larger than 64. It updates the cursor only when the padding and
payload both fit. Zero bytes, a zero or non-power-of-two alignment, and
insufficient space all return `nullptr` and increment `failed_requests`.
The cursor and live counts stay unchanged.
The default alignment is `alignof(std::max_align_t)`.

The [allocation snapshot](allocation-stats.md) reports 56 live bytes for
the full block above. Rewind restores live bytes and block count along
with the cursor. Reset clears all three.

## Keep the header and discard temporary fields

```cpp
#include <nexus/memory/bump_allocator.hpp>

int main() {
    nexus::memory::BumpAllocator scratch(64);
    auto* header = scratch.try_allocate(3, 1);
    if (header == nullptr) {
        return 1;
    }
    header[0] = std::byte{0x42};
    const auto after_header = scratch.checkpoint();

    auto* field = scratch.try_allocate(5, 8);
    if (field == nullptr) {
        return 1;
    }
    field[0] = std::byte{0x10};  // Cursor is 13.
    if (!scratch.rewind(after_header)) {
        return 1;
    }
    // Cursor is 3 again. The header survives and field is invalid.
    if (header[0] != std::byte{0x42} || scratch.remaining() != 61) {
        return 1;
    }
    scratch.reset();  // The header is invalid too.
    return scratch.remaining() == 64 ? 0 : 1;
}
```

Checkpoints form a stack. If you save A and then B, rewind B before A.
Each token holds the cursor, live counts and its parent checkpoint's ID.
The worker stores the stack by keeping the tokens. Two marks at the same
offset have distinct IDs. Copies share one use. `rewind()` returns `false`
and leaves the state unchanged for a default, foreign, out-of-order,
consumed or reset token. A reset drops every mark. The 64-bit ID counter
continues across resets and `checkpoint()` throws `std::overflow_error` if
it runs out of IDs.

## Object lifetimes

- Keep the allocator on one worker thread. It has no locks. A supplied
  `std::pmr::memory_resource` must outlive it. Positive capacity reserves
  one [aligned block](aligned-buffer.md) at construction. Zero capacity
  stays empty. The block never grows.
- Treat returned pointers as borrowed, uninitialized storage. Stop using
  pointers, references and views into discarded bytes immediately. Never
  use a checkpoint after its allocator is destroyed.
- For a C++ object, request `sizeof(T)` bytes at `alignof(T)`, check for
  failure and construct it with `std::construct_at`. Call `std::destroy_at`
  for nontrivially destructible objects before discarding their storage.
  The allocator never calls their destructors.
- Rewind and reset make space reusable in constant time. They leave old
  contents in memory. Initialize bytes before reading or forwarding them.
  Only allocator destruction releases the block back to its resource.

## Verification and measurements

The [allocator tests](../tests/memory/bump_allocator_test.cpp) cover
the table above, failed requests, a 256-byte alignment, nested and invalid
marks, zero capacity, construction failure and 128 batches on one block.
When the arena was introduced, all 21 project tests passed in Release and
three times each in Debug, ASan/UBSan with leak detection and TSan. See the
[sanitizer commands](linux-ci.md) and [diagnostics results](allocation-stats.md).

```sh
cmake --preset tests && cmake --build --preset tests
ctest --preset tests -R '^BumpAllocator\.' --repeat until-fail:3
```

One [Release benchmark iteration](../benchmarks/bump_allocator_benchmark.cpp)
repeats the four requests above 16 times, keeping all 64 allocations live
until the end of the batch. The scratch allocator uses a 1,024-byte block.
The direct version allocates and deallocates each block through
`std::pmr::new_delete_resource()`. Both exclude setup, payload writes and
packet I/O.

| Method | Median CPU time per batch |
| --- | ---: |
| 64 scratch allocations and one reset | 281 ns |
| 64 direct allocations and 64 deallocations | 1,520 ns |

These local medians come from nine interleaved repetitions with GCC 13.1
on an Intel Core i5-11320H with CPU frequency scaling enabled.

```sh
cmake --preset benchmarks && cmake --build --preset benchmarks
./build/benchmarks/nexus-benchmarks --benchmark_filter='^BM_(BumpBatch|DirectScratchBatch)$' \
  --benchmark_repetitions=9 --benchmark_min_time=0.25s \
  --benchmark_enable_random_interleaving=true --benchmark_display_aggregates_only=true
```
