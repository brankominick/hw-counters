// timer.h

#pragma once

#include <atomic>
#include <time.h>

namespace hw_counters {

// Lightweight monotonic wall-clock and calling-thread CPU-time timer.
// Wall time uses a raw monotonic clock (immune to NTP slew) and is bracketed inside
// the CPU-time calls so the CPU-time syscall latency stays outside wall_ns().
class Timer {
public:
    void start() {
        stopped_ = false;
        cpu_ok_  = (clock_gettime(kCpuClock,  &cpu_start_)  == 0);
        wall_ok_ = (clock_gettime(kWallClock, &wall_start_) == 0);
        started_ = wall_ok_ || cpu_ok_;
        std::atomic_signal_fence(std::memory_order_seq_cst);
    }

    void stop() {
        std::atomic_signal_fence(std::memory_order_seq_cst);
        if (!started_ || stopped_) return;
        wall_ok_ = wall_ok_ && (clock_gettime(kWallClock, &wall_end_) == 0);
        cpu_ok_  = cpu_ok_  && (clock_gettime(kCpuClock,  &cpu_end_)  == 0);
        stopped_ = true;
    }

    double wall_ns() const {
        return (stopped_ && wall_ok_) ? diff_ns(wall_start_, wall_end_) : 0.0;
    }

    double cpu_ns() const {
        return (stopped_ && cpu_ok_) ? diff_ns(cpu_start_, cpu_end_) : 0.0;
    }

    bool valid() const { return stopped_ && wall_ok_ && cpu_ok_; }

private:
#if defined(__APPLE__) && defined(CLOCK_UPTIME_RAW)
    static constexpr clockid_t kWallClock = CLOCK_UPTIME_RAW;
#elif defined(CLOCK_MONOTONIC_RAW)
    static constexpr clockid_t kWallClock = CLOCK_MONOTONIC_RAW;
#else
    static constexpr clockid_t kWallClock = CLOCK_MONOTONIC;
#endif
    static constexpr clockid_t kCpuClock  = CLOCK_THREAD_CPUTIME_ID;

    struct timespec wall_start_ = {}, wall_end_ = {};
    struct timespec cpu_start_  = {}, cpu_end_  = {};
    bool started_ = false;
    bool stopped_ = false;
    bool wall_ok_ = false;
    bool cpu_ok_  = false;

    static double diff_ns(const struct timespec& a, const struct timespec& b) {
        return static_cast<double>(b.tv_sec  - a.tv_sec)  * 1e9
             + static_cast<double>(b.tv_nsec - a.tv_nsec);
    }
};

}  // namespace hw_counters
