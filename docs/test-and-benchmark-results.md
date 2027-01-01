# NEX-01 test and benchmark results

The checks ran on Ubuntu 22.04 with GCC 13.1, CMake 3.22.1 and Ninja 1.10.1
on an Intel Core i5-11320H. The [README](../README.md) lists the build commands.

## Smoke test

I temporarily changed the expected version to `"deliberate-mismatch"` in
`tests/version_test.cpp`, rebuilt and ran `ctest --preset tests`. GoogleTest
reported the actual value `"0.1.0"` and CTest exited with code **8**.

I restored `EXPECT_STREQ(EXPECTED_VERSION, nexus::version())`, rebuilt and
ran the same command. CTest exited with code **0** and printed this summary.

```text
    Start 1: Version.MatchesProjectVersion
1/1 Test #1: Version.MatchesProjectVersion ....   Passed    0.00 sec

100% tests passed, 0 tests failed out of 1

Total Test time (real) =   0.00 sec
```

`ctest --preset tests -N` listed only `Version.MatchesProjectVersion`.
`ctest --test-dir build/benchmarks -N` listed zero tests.

## Release benchmark

```sh
./build/benchmarks/nexus-benchmarks --benchmark_repetitions=3
```

```text
Benchmark                  Time             CPU   Iterations
BM_Version             0.619 ns        0.619 ns   1032970378
BM_Version             0.608 ns        0.608 ns   1032970378
BM_Version             0.600 ns        0.600 ns   1032970378
```

The median was **0.608 ns per iteration**. Each iteration retrieved a pointer
to a string literal. This measurement includes loop overhead and excludes
printing the version. CPU frequency scaling was enabled, so the results can
vary between runs. No timing value affects the smoke test.
