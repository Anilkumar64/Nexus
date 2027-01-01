#include <nexus/runtime/thread_pool.hpp>

#include <sched.h>

#include <cerrno>
#include <cstdio>
#include <limits>
#include <memory>
#include <new>

namespace nexus::runtime {
namespace {

struct FreeCpuSet {
    void operator()(cpu_set_t* mask) const noexcept {
        CPU_FREE(mask);
    }
};

// Linux may require a mask larger than cpu_set_t, even for a small allowed subset.
class CpuMask {
  public:
    CpuMask() {
        for (;;) {
            mask_.reset(CPU_ALLOC(bits_));
            if (!mask_) {
                throw std::bad_alloc{};
            }
            const auto bytes = CPU_ALLOC_SIZE(bits_);
            if (sched_getaffinity(0, bytes, mask_.get()) == 0) {
                return;
            }
            const int error = errno;
            if (error != EINVAL || bits_ > std::numeric_limits<int>::max() / 2) {
                throw std::system_error(error, std::generic_category(), "sched_getaffinity");
            }
            bits_ *= 2;
        }
    }

    [[nodiscard]] bool contains(int cpu) const noexcept {
        return cpu >= 0 && cpu < bits_ && CPU_ISSET_S(cpu, CPU_ALLOC_SIZE(bits_), mask_.get());
    }

    [[nodiscard]] std::vector<int> ids() const {
        std::vector<int> result;
        const auto count =
            static_cast<std::size_t>(CPU_COUNT_S(CPU_ALLOC_SIZE(bits_), mask_.get()));
        result.reserve(count);
        for (int cpu = 0; cpu < bits_ && result.size() < count; ++cpu) {
            if (contains(cpu)) {
                result.push_back(cpu);
            }
        }
        return result;
    }

    [[nodiscard]] std::error_code pin_current_thread(int cpu) noexcept {
        const auto bytes = CPU_ALLOC_SIZE(bits_);
        CPU_ZERO_S(bytes, mask_.get());
        CPU_SET_S(cpu, bytes, mask_.get());
        if (sched_setaffinity(0, bytes, mask_.get()) != 0) {
            return {errno, std::generic_category()};
        }
        return {};
    }

  private:
    int bits_ = CPU_SETSIZE;
    std::unique_ptr<cpu_set_t, FreeCpuSet> mask_;
};

} // namespace

std::vector<int> ThreadPool::allowed_cpus() {
    return CpuMask{}.ids();
}

void ThreadPool::configure_placement(std::size_t index) noexcept {
    auto& placement = placements_[index];
    try {
        CpuMask inherited;
        const auto cpu = placement.requested_cpu;
        // setaffinity can widen a taskset restriction. Check membership first.
        if (cpu && inherited.contains(*cpu)) {
            placement.error = inherited.pin_current_thread(*cpu);
            if (placement.error) {
                std::fprintf(stderr,
                             "Nexus ThreadPool worker %zu could not pin to CPU %d "
                             "(sched_setaffinity error %d), keeping inherited affinity\n",
                             index, *cpu, placement.error.value());
            }
            placement.effective_cpus = allowed_cpus();
        } else {
            if (cpu) {
                placement.error = std::make_error_code(std::errc::invalid_argument);
                std::fprintf(
                    stderr,
                    "Nexus ThreadPool worker %zu requested CPU %d outside its allowed set, "
                    "keeping inherited affinity\n",
                    index, *cpu);
            }
            placement.effective_cpus = inherited.ids();
        }
    } catch (const std::system_error& error) {
        placement.error = error.code();
        std::fprintf(stderr, "Nexus ThreadPool worker %zu affinity error: %s\n", index,
                     error.what());
    } catch (const std::bad_alloc&) {
        placement.error = std::make_error_code(std::errc::not_enough_memory);
        std::fprintf(stderr, "Nexus ThreadPool worker %zu could not allocate a CPU mask\n", index);
    }
    placement.observed_cpu = sched_getcpu();
    if (placement.observed_cpu == -1 && !placement.error) {
        placement.error = {errno, std::generic_category()};
        std::fprintf(stderr, "Nexus ThreadPool worker %zu could not sample its CPU\n", index);
    }
}

} // namespace nexus::runtime
