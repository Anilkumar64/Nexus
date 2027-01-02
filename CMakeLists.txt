cmake_minimum_required(VERSION 3.22...3.24)
project(NexusCore VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(nexus_core STATIC
    src/version.cpp
    src/logging/log_record.cpp
    src/memory/aligned_buffer.cpp
    src/memory/bump_allocator.cpp
    src/memory/fixed_buffer_pool.cpp
    src/runtime/cpu_affinity.cpp
    src/runtime/thread_pool.cpp
)
target_include_directories(nexus_core PUBLIC include)
target_link_libraries(nexus_core PUBLIC Threads::Threads)
target_compile_definitions(nexus_core PRIVATE NEXUS_VERSION="${PROJECT_VERSION}")

add_executable(nexus-core apps/main.cpp)
target_link_libraries(nexus-core PRIVATE nexus_core)

option(BUILD_TESTING "Build NEXUS correctness tests" OFF)
option(NEXUS_BUILD_BENCHMARKS "Build NEXUS timing benchmarks" OFF)
include(FetchContent)

if(BUILD_TESTING)
    enable_testing()
    set(BUILD_GMOCK OFF CACHE BOOL "")
    set(INSTALL_GTEST OFF CACHE BOOL "")
    FetchContent_Declare(googletest
        URL https://codeload.github.com/google/googletest/tar.gz/refs/tags/v1.17.0
        URL_HASH SHA512=0f57e9ef06925e5b7722df1eb92ef5850e8dce79220ea16a8aaff586a71c0b01460ef1713649ee24ffedb2e6ad5a51e9198c5a5ae1b2789e43feb1f494e7d45c
    )
    FetchContent_MakeAvailable(googletest)

    add_executable(nexus-tests
        tests/version_test.cpp
        tests/logging/log_record_test.cpp
        tests/memory/aligned_buffer_test.cpp
        tests/memory/bump_allocator_test.cpp
        tests/memory/fixed_buffer_pool_test.cpp
        tests/packet_batch_test.cpp
        tests/resource_batch_test.cpp
        tests/runtime/bounded_queue_test.cpp
        tests/runtime/priority_test.cpp
        tests/runtime/spsc_ring_test.cpp
        tests/runtime/task_future_test.cpp
        tests/runtime/thread_pool_test.cpp
        tests/runtime/worker_affinity_test.cpp
    )
    target_include_directories(nexus-tests PRIVATE benchmarks)
    target_link_libraries(nexus-tests PRIVATE nexus_core GTest::gtest_main)
    target_compile_definitions(nexus-tests PRIVATE EXPECTED_VERSION="${PROJECT_VERSION}")
    include(GoogleTest)
    # Run discovery under the same sanitizer environment as the tests.
    gtest_discover_tests(nexus-tests DISCOVERY_MODE PRE_TEST)
endif()

if(NEXUS_BUILD_BENCHMARKS)
    # Skip the framework's own tests so timing builds don't need GoogleTest.
    set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "")
    set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "")
    FetchContent_Declare(benchmark
        URL https://codeload.github.com/google/benchmark/tar.gz/refs/tags/v1.9.5
        URL_HASH SHA512=f207a63868e0c52f31a66ff9fd0ee75183ce3aaaa0946b00a49b77836507363bac8574feef8d9da82810a3167847303d6edf939e74802ad17e5a615bbf61e372
    )
    FetchContent_MakeAvailable(benchmark)

    add_executable(nexus-benchmarks
        benchmarks/version_benchmark.cpp
        benchmarks/log_record_benchmark.cpp
        benchmarks/aligned_buffer_benchmark.cpp
        benchmarks/allocator_benchmark.cpp
        benchmarks/bump_allocator_benchmark.cpp
        benchmarks/fixed_buffer_pool_benchmark.cpp
        benchmarks/spsc_ring_benchmark.cpp
        benchmarks/thread_pool_benchmark.cpp
    )
    target_link_libraries(nexus-benchmarks PRIVATE nexus_core benchmark::benchmark_main)
endif()
