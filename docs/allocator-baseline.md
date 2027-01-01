# NEX-02 packet allocator baseline

For 1,500-byte packets, the pool had the lowest median batch time on this
machine. The arena took 20% longer. For 64-byte blocks the arena had the
lowest median, although its range overlapped the pool's. The choice also
depends on when the worker can release each block.

**Use a pool for independent packet lifetimes.** A worker can return one
slot while another packet is still queued. **Use an arena for shared
lifetimes**, such as temporary parser fields consumed within one batch.
Reset makes every address in the batch available for reuse. If a queued
packet still refers to one of those addresses, the next batch can overwrite
its data. A checkpoint only releases the most recent group of allocations.

## Steady-state throughput

Each row summarizes nine randomly interleaved Release repetitions. Times
are elapsed nanoseconds per batch of 64 blocks. The range spans the fastest
and slowest repetition averages. Throughput counts completed blocks per
second, including the memory touches and reclamation.

| Payload | Allocator | Median ns/batch | Range ns/batch | Million blocks/s |
| ---: | --- | ---: | ---: | ---: |
| 64 B | Pool | 447 | 431–494 | 143.21 |
| 64 B | Arena | 416 | 399–521 | 153.81 |
| 64 B | `new` / `delete` | 929 | 912–1,096 | 68.90 |
| 64 B | `malloc` / `free` | 836 | 821–1,004 | 76.53 |
| 1,500 B | Pool | 1,502 | 1,408–1,593 | 42.61 |
| 1,500 B | Arena | 1,802 | 1,767–1,862 | 35.51 |
| 1,500 B | `new` / `delete` | 4,430 | 4,219–4,776 | 14.45 |
| 1,500 B | `malloc` / `free` | 4,287 | 4,090–6,005 | 14.93 |

Both heap paths had higher median times than the pool and arena at both
sizes. The 1,500-byte `malloc` run reaching 6,005 ns is included. The
two heap ranges overlap, so a small difference in their medians is weak
evidence for choosing between them.

## Setup cost

The [setup benchmark](../benchmarks/allocator_benchmark.cpp) times 16
constructions in one steady-clock interval to spread the cost of reading
the clock. Each instance has room for 64 blocks. Destruction occurs after
the interval. Read the `ns_per_setup` counter for one instance. The
benchmark's main time column covers all 16.

| Payload | Allocator | Median ns/instance | Range ns/instance |
| ---: | --- | ---: | ---: |
| 64 B | Pool | 70 | 64–98 |
| 64 B | Arena | 96 | 83–110 |
| 1,500 B | Pool | 1,039 | 774–1,260 |
| 1,500 B | Arena | 1,325 | 1,207–1,480 |

The arena had a higher median setup cost at both sizes. The direct heap
APIs have no explicit per-worker setup. Their allocation and deallocation
costs occur in the steady-state loop. These measurements describe repeated
construction in a running process. They exclude process startup and the
first payload write.

## How the workload stays identical

All four paths run [the same batch function](../benchmarks/packet_batch.hpp).
The worker constructs its allocator and warms it with one untimed batch.
Each timed iteration then performs the following work.

1. Acquire 64 live blocks with the same payload size and an alignment
   requirement of `alignof(std::max_align_t)`, 16 bytes here. The pool
   and arena reserve the same padded stride. The heap paths use
   `::operator new(bytes, std::nothrow)` and `std::malloc(bytes)`.
2. Fill every byte of block 1 with 1, block 2 with 2, through block 64.
   One batch writes 4,096 or 96,000 payload bytes. Padding stays untouched.
3. After a compiler barrier, read the first and last byte of every block.
   Those 128 reads must sum to 4,160. A failed request, checksum mismatch
   or unsuccessful return fails the benchmark.
4. Return all slots, reset the arena once, or call the matching heap
   deallocator for every block. No block is released before the reads.

The [CTest checks](../tests/packet_batch_test.cpp) inspect every byte and
alignment while all blocks are live, repeat three batches per size and
allocator, and verify the pool and arena return to zero outstanding blocks.
They also force exhaustion partway through a batch and corrupt a checksum.
Timing has no pass threshold.

## Cleanup after exceptions

The [batch guard](../benchmarks/batch_cleanup.hpp) counts a block only
after its pointer is stored. If allocation five throws, the destructor
releases slots zero through three, using each request's original size and
alignment. This also works when an inspector throws after all 64 blocks
are live. The exception continues to the caller.

On the normal packet path, `finish()` clears the count and returns the
allocator's cleanup result. A failed return still fails the benchmark.
The destructor sees zero and skips a second release.

The [resource tests](../tests/resource_batch_test.cpp) fail requests 1,
5 and 64 and check each returned address, size and alignment. The
[packet tests](../tests/packet_batch_test.cpp) throw during inspection
and immediately reuse the allocator. Replaying the original failures
under Valgrind Memcheck and LeakSanitizer gave these results per run.

| Injected failure | Bytes lost before | Bytes lost after |
| --- | ---: | ---: |
| Inspection of 64 × 1,500 B with `new` | 96,000 | 0 |
| Same inspection with `malloc` | 96,000 | 0 |
| Fifth allocation in `BM_DirectScratchBatch` | 56 | 0 |
| Fifth allocation in `BM_DirectResourceBurst` | 6,000 | 0 |

The pool and arena previously held 64 outstanding blocks after the
inspection exception. Both now report zero immediately after the catch.
All 68 tests passed in Release and three times each in Debug, ASan/UBSan
with leak detection and TSan.

```sh
cmake --preset asan-ubsan && cmake --build --preset asan-ubsan
setarch "$(uname -m)" --addr-no-randomize ctest --preset asan-ubsan -R 'PacketBatch|ResourceBatch'
```

### Cost of exception-safe cleanup

Nine paired Release runs alternated which executable ran first, the
original build (`04b81f4`) or the fix. Both ran on logical CPU 2 of the
same i5-11320H using GCC 13.1. These are successful batches of 64 blocks.
The table shows median elapsed nanoseconds per batch and the range of
the nine repetition averages. These measurements exclude injected failures.

| Workload | Before | After |
| --- | ---: | ---: |
| Pool, 64 B | 478 (446–675) | 438 (417–544) |
| Pool, 1,500 B | 1,618 (1,493–1,770) | 1,575 (1,465–1,854) |
| Arena, 64 B | 437 (420–510) | 437 (420–548) |
| Arena, 1,500 B | 1,805 (1,780–1,868) | 1,810 (1,770–2,165) |
| `new`, 64 B | 973 (931–1,253) | 976 (936–1,039) |
| `new`, 1,500 B | 3,247 (3,145–4,022) | 3,223 (3,160–3,342) |
| `malloc`, 64 B | 829 (791–1,071) | 836 (817–865) |
| `malloc`, 1,500 B | 3,087 (2,995–3,825) | 3,117 (2,961–3,346) |
| Direct scratch batch | 1,412 (1,362–1,511) | 1,435 (1,385–1,565) |
| Direct packet burst | 5,923 (5,609–6,646) | 5,917 (5,603–6,876) |

The largest median slowdown was 1.7% for the direct scratch batch.
All ten ranges overlap. Use the following filter on each Release build
to repeat one side of a pair.

```sh
taskset --cpu-list 2 ./build/benchmarks/nexus-benchmarks \
  --benchmark_filter='^BM_(PacketBatch<|DirectScratchBatch$|DirectResourceBurst$)' \
  --benchmark_min_time=0.25s
```

## Reproduce the run

The host ran Ubuntu 22.04.5, Linux 6.8.0-149-generic x86-64, GCC 13.1,
glibc 2.35 and Google Benchmark 1.9.5 with `-O3 -DNDEBUG`. The Intel
Core i5-11320H has four cores, eight hardware threads and 8 MiB of L3
cache. The worker ran on logical CPU 2 with frequency scaling enabled.
This is a single-worker microbenchmark. It excludes network I/O, queues,
cross-thread transfers and parsing.

```sh
cmake --preset tests && cmake --build --preset tests
ctest --preset tests -R PacketBatch
cmake --preset benchmarks && cmake --build --preset benchmarks
taskset --cpu-list 2 ./build/benchmarks/nexus-benchmarks \
  --benchmark_filter='^BM_Packet(Setup|Batch)<' \
  --benchmark_min_time=0.25s --benchmark_repetitions=9 \
  --benchmark_enable_random_interleaving=true --benchmark_display_aggregates_only=true \
  --benchmark_out=build/benchmarks/packet-baseline.json --benchmark_out_format=json
```

Choose an available logical CPU if CPU 2 is unavailable. The JSON contains
individual repetitions as well as aggregates. The [recorded CSV](allocator-baseline.csv)
keeps the iteration counts and all nine times per case. Each `Batch` value
is the mean wall time per batch in nanoseconds. Each `Setup` value is the
mean nanoseconds per instance, with 16 instances per iteration. Median
throughput in millions of blocks per second equals 64,000 divided by the
unrounded median batch time in nanoseconds.
