# Reproducing Linux CI

The [workflow](../.github/workflows/ci.yml) runs on pull requests, pushes to
`main` and manual dispatches. Use the job name to choose the check to reproduce.
All six jobs must pass for a green workflow. A failed matrix job leaves its
siblings running so reviewers can see every result.

## Formatting and static analysis

Run these commands from the repository root in Bash with GCC 13, Clang tools
18, CMake, Ninja and Git available. The Git file list excludes downloaded
dependencies. The first configure downloads the pinned test and benchmark
archives to generate compiler commands for all four project source files.

```bash
set -o pipefail
export CXX=g++-13
git ls-files -z -- '*.cpp' '*.cc' '*.cxx' '*.hpp' '*.h' '*.hh' '*.hxx' |
  xargs -0 -r clang-format-18 --dry-run --Werror

cmake --preset tests -B build/tidy \
  -DNEXUS_BUILD_BENCHMARKS=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
git ls-files -z -- '*.cpp' '*.cc' '*.cxx' |
  xargs -0 -r clang-tidy-18 -p build/tidy --quiet
```

The formatter reports the file, line and column without editing the file.
Use `clang-format-18 -i path/to/file.cpp` to apply the rules in
[`.clang-format`](../.clang-format). The [clang-tidy configuration](../.clang-tidy)
treats reported warnings as errors. Its compilation database supplies the
same include directories and definitions the compiler uses.

## Build and runtime checks

The [application checks](../README.md#repository-and-application-build-checks)
build fresh Debug and Release checkouts. To exercise the current working tree
with CTest, run the block for the failing job.

```bash
cmake --preset tests && cmake --build --preset tests
ctest --preset tests

cmake --preset asan-ubsan && cmake --build --preset asan-ubsan
setarch "$(uname -m)" --addr-no-randomize ctest --preset asan-ubsan

cmake --preset tsan && cmake --build --preset tsan
setarch "$(uname -m)" --addr-no-randomize ctest --preset tsan
```

AddressSanitizer detects invalid memory accesses. UndefinedBehaviorSanitizer
catches errors such as signed integer overflow. ThreadSanitizer detects data
races and needs a separate binary from AddressSanitizer. The presets stop on
findings and print the failed test's output. Timing benchmarks stay separate.

On the local Linux host, GCC's sanitizer runtimes encountered address layout
conflicts during startup. `setarch` disables address randomization only for
the sanitizer CTest process and its children. CTest discovers the GoogleTest
cases at test time so discovery uses the same environment.

## NEX-01 verification

The following checks ran on a disposable `test/nex-01-ci` branch under Ubuntu
22.04 with GCC 13.1, Clang tools 18.1.8 and CMake 3.22.1. Each intentional
defect produced a nonzero exit. The table records the first diagnostic or
test name and the result after restoring the files.

| Check | Temporary defect | Reported location or test | Exit | Restored |
| --- | --- | --- | ---: | --- |
| Formatting | Extra spaces in `main` | `apps/main.cpp:5:4` | 123 | Passed |
| clang-tidy | Unused iteration value | `benchmarks/version_benchmark.cpp:6:15` | 123 | Passed |
| Build | Forced compiler error | `src/version.cpp:11:2` | 1 | Debug and Release passed |
| CTest | Wrong expected value | `CIProbe.DeliberateFailure` | 8 | 1/1 passed |
| ASan and UBSan | Use after free and signed overflow | `CIProbe.UseAfterFree`, `CIProbe.Overflow` | 8 | 1/1 passed |
| TSan | Unsynchronized writes | `CIProbe.Race` | 8 | 1/1 passed |

The two tool pipelines returned 123 through `xargs`. The restored branch
passed `actionlint` 1.7.9 and all six checks. The temporary probes were
removed. The permanent suite currently exercises the version lookup.
