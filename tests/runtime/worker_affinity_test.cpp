#include "worker_gate.hpp"

#include <nexus/runtime/thread_pool.hpp>

#include <gtest/gtest.h>
#include <sched.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <future>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {

using nexus::runtime::ThreadPool;
using nexus::runtime::test::Gate;
using namespace std::chrono_literals;

TEST(WorkerAffinity, DefaultWorkersKeepTheirInheritedSet) {
    const auto allowed = ThreadPool::allowed_cpus();
    ASSERT_FALSE(allowed.empty());
    EXPECT_TRUE(std::ranges::is_sorted(allowed));
    EXPECT_TRUE(std::ranges::binary_search(allowed, sched_getcpu()));
    ThreadPool pool(2);
    const auto& placements = pool.worker_placements();
    ASSERT_EQ(placements.size(), 2U);
    for (const auto& worker : placements) {
        EXPECT_FALSE(worker.requested_cpu);
        EXPECT_FALSE(worker.error);
        EXPECT_EQ(worker.effective_cpus, allowed);
        EXPECT_TRUE(std::ranges::binary_search(allowed, worker.observed_cpu));
    }
    EXPECT_EQ(pool.submit_future(ThreadPool::allowed_cpus).get(), allowed);
}

TEST(WorkerAffinity, EveryPinnedWorkerRunsOnItsAssignedCpu) {
    const auto allowed = ThreadPool::allowed_cpus();
    ASSERT_FALSE(allowed.empty());
    std::array<Gate, 4> gates;
    const auto count = std::min(allowed.size(), gates.size());
    ThreadPool::Config config{.worker_count = count};
    for (std::size_t i = 0; i < count; ++i) {
        config.worker_cpus.emplace_back(allowed[i]);
    }
    ThreadPool pool(config);
    // Hold each job until every worker is occupied. Queue order alone cannot
    // guarantee that two submissions were handled by different workers.
    std::vector<std::future<int>> jobs;
    jobs.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        jobs.push_back(pool.submit_future([&, i] {
            const int cpu = sched_getcpu();
            EXPECT_EQ(ThreadPool::allowed_cpus(), std::vector<int>{cpu});
            gates[i].pause();
            EXPECT_EQ(sched_getcpu(), cpu);
            return cpu;
        }));
        ASSERT_TRUE(gates[i].entered.try_acquire_for(5s));
    }
    for (auto& gate : gates) {
        gate.resume.release();
    }
    pool.stop();
    std::vector<int> observed;
    observed.reserve(jobs.size());
    for (auto& job : jobs) {
        observed.push_back(job.get());
    }
    std::ranges::sort(observed);
    const auto& placements = pool.worker_placements();
    ASSERT_EQ(placements.size(), count);
    for (std::size_t i = 0; i < count; ++i) {
        EXPECT_EQ(observed[i], allowed[i]);
        EXPECT_EQ(placements[i].requested_cpu, allowed[i]);
        EXPECT_FALSE(placements[i].error);
        EXPECT_EQ(placements[i].effective_cpus, std::vector<int>{allowed[i]});
        EXPECT_EQ(placements[i].observed_cpu, allowed[i]);
    }
    EXPECT_EQ(ThreadPool::allowed_cpus(), allowed);
}

TEST(WorkerAffinity, OptionalAndOmittedEntriesLeaveOtherWorkersAlone) {
    const auto allowed = ThreadPool::allowed_cpus();
    ASSERT_FALSE(allowed.empty());
    ThreadPool pool({.worker_count = 3, .worker_cpus = {std::nullopt, allowed.back()}});
    const auto& workers = pool.worker_placements();
    ASSERT_EQ(workers.size(), 3U);
    EXPECT_FALSE(workers[0].requested_cpu);
    EXPECT_EQ(workers[0].effective_cpus, allowed);
    EXPECT_EQ(workers[1].effective_cpus, std::vector<int>{allowed.back()});
    EXPECT_FALSE(workers[1].error);
    EXPECT_FALSE(workers[2].requested_cpu);
    EXPECT_EQ(workers[2].effective_cpus, allowed);
}

TEST(WorkerAffinity, InvalidCpuReportsTheRequestAndStillRunsJobs) {
    const auto allowed = ThreadPool::allowed_cpus();
    int outside = 0;
    while (std::ranges::binary_search(allowed, outside)) {
        ++outside;
    }
    for (int cpu : {outside, -1, std::numeric_limits<int>::max()}) {
        SCOPED_TRACE(cpu);
        testing::internal::CaptureStderr();
        ThreadPool pool({.worker_count = 1, .worker_cpus = {cpu}});
        const auto& worker = pool.worker_placements().front();
        const auto diagnostic = testing::internal::GetCapturedStderr();
        EXPECT_NE(diagnostic.find("worker 0 requested CPU " + std::to_string(cpu)),
                  std::string::npos);
        EXPECT_EQ(worker.requested_cpu, cpu);
        EXPECT_EQ(worker.error, std::errc::invalid_argument);
        EXPECT_EQ(worker.effective_cpus, allowed);
        EXPECT_TRUE(std::ranges::binary_search(allowed, worker.observed_cpu));
        EXPECT_EQ(pool.submit_future(ThreadPool::allowed_cpus).get(), allowed);
    }
}

TEST(WorkerAffinity, ChildPoolCannotWidenAnInheritedRestriction) {
    const auto allowed = ThreadPool::allowed_cpus();
    ASSERT_FALSE(allowed.empty());
    const int pinned = allowed.back();
    const int other = allowed.size() > 1 ? allowed.front() : pinned + 1;
    ThreadPool parent({.worker_count = 1, .worker_cpus = {pinned}});
    auto result = parent.submit_future([=] {
        ThreadPool child({.worker_count = 1, .worker_cpus = {other}});
        EXPECT_EQ(child.worker_placements().front().error, std::errc::invalid_argument);
        return child.submit_future(ThreadPool::allowed_cpus).get();
    });
    ASSERT_EQ(result.wait_for(5s), std::future_status::ready);
    EXPECT_EQ(result.get(), std::vector<int>{pinned});
    EXPECT_EQ(ThreadPool::allowed_cpus(), allowed);
}

} // namespace
