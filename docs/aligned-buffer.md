# NEX-02 aligned storage

An object with 64-byte alignment must start at an address divisible by 64.
The byte count is independent of that boundary. This example reserves 65
bytes, writes the last byte and transfers ownership without copying storage.

```cpp
#include <nexus/memory/aligned_buffer.hpp>

#include <cassert>
#include <cstdint>
#include <utility>

void transfer_buffer() {
    nexus::memory::AlignedBuffer source(65, 64);
    auto* address = source.data();
    assert(reinterpret_cast<std::uintptr_t>(address) % 64 == 0);
    address[64] = std::byte{0x42};

    auto destination = std::move(source);
    assert(source.empty());
    assert(destination.data() == address);
    assert(destination.data()[64] == std::byte{0x42});
} // The destination releases the storage here.
```

## Ownership and lifetime

The [implementation](../src/memory/aligned_buffer.cpp) stores the pointer,
size, alignment and allocating resource together. `std::exchange` transfers
all four fields and clears the source. Move assignment first releases the
destination's old block. Self-move leaves the buffer unchanged. Copying is
disabled so only one destructor owns each release.

The default allocator is `std::pmr::new_delete_resource()`. If you supply a
different memory resource, it must outlive every block it allocates, including
blocks moved to other owners. Treat `data()` as a borrowed pointer.

The buffer owns uninitialized bytes. For a typed object, use `sizeof(T)`
and `alignof(T)`, construct it with `std::construct_at` and destroy it with
`std::destroy_at` before releasing its storage. The
[over-aligned object test](../tests/memory/aligned_buffer_test.cpp) shows this.

## Requests and errors

| Request | Result |
| --- | --- |
| Default construction or zero bytes with valid alignment | No allocation. Data is null and both size and alignment are zero. |
| Nonzero bytes with valid alignment | Exactly the requested byte count is passed to the resource. |
| Alignment of zero, a non-power of two or a value above `PTRDIFF_MAX` | Throws `std::invalid_argument`, even for zero bytes. |
| Size above `PTRDIFF_MAX - (alignment - 1)` | Throws `std::length_error` before allocation. |
| Resource cannot allocate | Propagates `std::bad_alloc`. An existing owner survives a failed replacement. |

The size check leaves room for worst-case alignment padding within the
pointer-difference range. Subtracting first avoids an overflowing addition.
The tests use `std::pmr::null_memory_resource()` to force failure without
requesting real memory from the OS.

## Verification and measurement

The ordinary, ASan/UBSan and TSan presets each passed all nine tests.
The tests cover 16-, 32- and 64-byte boundaries, odd sizes, alignment 3,
overflow and simulated failure. Two tracking resources check the pointer,
size, alignment and release count when moving into an occupied buffer.

The [Release benchmark](../benchmarks/aligned_buffer_benchmark.cpp) times
one allocation and release at 64-byte alignment, without writing to the
payload. Both paths use the same resource. These are median CPU times from
seven interleaved runs on an Intel Core i5-11320H with GCC 13.1.

| Bytes | Direct resource | AlignedBuffer |
| ---: | ---: | ---: |
| 65 | 55.2 ns | 61.7 ns |
| 4096 | 70.5 ns | 74.6 ns |

CPU frequency scaling was enabled. Run-to-run variation was large enough
that the differences should be treated as local observations.

```sh
cmake --preset benchmarks && cmake --build --preset benchmarks
./build/benchmarks/nexus-benchmarks --benchmark_filter='BM_(AlignedBuffer|DirectResource)/' \
  --benchmark_repetitions=7 --benchmark_min_time=0.2s \
  --benchmark_enable_random_interleaving=true --benchmark_report_aggregates_only=true
```
