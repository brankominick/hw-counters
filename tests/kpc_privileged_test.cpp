#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef __APPLE__
#include <pthread/qos.h>
#include <sys/sysctl.h>
#endif

#include "hw_counters/counter_backend.h"
#include "hw_counters/timer.h"

namespace {

// Throw instead of std::exit(1) so stack unwinding runs ~MacosKpcBackend()
// and disables global kernel PMU counting even on test failure.
void require(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

// Strided read over a 32 MiB buffer to induce deterministic L1D load and TLB misses.
uint64_t run_load_kernel(const std::vector<uint64_t>& buf) {
    uint64_t sum = 0;
    constexpr size_t kStride = 512;  // 4096 bytes (touches every 16 KiB page rapidly)
    for (int pass = 0; pass < 4; ++pass) {
        for (size_t i = 0; i < buf.size(); i += kStride) {
            sum += buf[i];
        }
    }
    return sum;
}

// Strided write over a 32 MiB buffer to induce deterministic L1D store and TLB misses.
void run_store_kernel(std::vector<uint64_t>& buf) {
    constexpr size_t kStride = 512;
    for (int pass = 0; pass < 4; ++pass) {
        for (size_t i = 0; i < buf.size(); i += kStride) {
            buf[i] += 1;
        }
    }
}

// L1-resident negative control: same total load count (~32,768) inside a 16 KiB buffer.
uint64_t run_l1_resident_kernel(const std::vector<uint64_t>& small_buf) {
    uint64_t sum = 0;
    constexpr size_t kStride = 16;  // 128 B cache-line stride over 16 KiB = 128 lines
    for (int pass = 0; pass < 256; ++pass) {
        for (size_t i = 0; i < small_buf.size(); i += kStride) {
            sum += small_buf[i];
        }
    }
    return sum;
}

#ifdef __APPLE__
// Kernel-trap loop to verify kpc_user_only=true suppresses EL1 cache misses.
uint64_t run_syscall_kernel(int iters) {
    uint64_t acc = 0;
    char out[64] = {};
    for (int i = 0; i < iters; ++i) {
        size_t len = sizeof(out);
        if (sysctlbyname("kern.ostype", out, &len, nullptr, 0) == 0) {
            acc += static_cast<unsigned char>(out[0]);
        }
    }
    return acc;
}
#endif

}  // namespace

int main() {
    try {
#ifdef __APPLE__
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
        constexpr size_t kElems = (32u << 20) / sizeof(uint64_t);
        std::vector<uint64_t> buf(kElems, 1);

        constexpr size_t kSmallElems = (16u << 10) / sizeof(uint64_t);
        std::vector<uint64_t> small_buf(kSmallElems, 1);

        uint64_t base_ld_miss = 0;
        uint64_t base_st_miss = 0;
        uint64_t base_tlb_miss = 0;
        volatile uint64_t sink = 0;

        // 1. Verify rotation invariance across kpc_rotate in {0, 1, 2} for load, store, and TLB misses.
        for (int rot = 0; rot < 3; ++rot) {
            hw_counters::CounterOptions opts;
            opts.kpc_rotate = rot;
            opts.kpc_user_only = false;
            opts.verbose = true;
            auto backend = hw_counters::make_counter_backend(opts);
            require(backend->available(),
                    "privileged KPC test requires root (sudo) on supported Apple Silicon");
            require(backend->name() == "macos_kpc", "expected macos_kpc backend");

            const std::string cfg = backend->config();
            require(cfg.find("\"chip_family\"") != std::string::npos, "config missing chip_family");
            require(cfg.find("\"fixed_user_only\":false") != std::string::npos,
                    "config missing fixed_user_only");

            // Load-miss + TLB-miss interval
            sink = sink + run_load_kernel(buf);  // warm
            require(backend->start(), "start() failed (load)");
            hw_counters::Timer timer;
            timer.start();
            sink = sink + run_load_kernel(buf);
            timer.stop();
            auto ld_snap = backend->stop();

            require(ld_snap.available, "stop() returned unavailable snapshot (load)");
            require(ld_snap.has(hw_counters::CounterSnapshot::kValidCycles) &&
                    ld_snap.has(hw_counters::CounterSnapshot::kValidInstructions) &&
                    ld_snap.has(hw_counters::CounterSnapshot::kValidL1dLdMiss) &&
                    ld_snap.has(hw_counters::CounterSnapshot::kValidL1dStMiss) &&
                    ld_snap.has(hw_counters::CounterSnapshot::kValidL1dTlbMiss),
                    "KPC snapshot valid_mask missing expected bits");
            require(!ld_snap.has(hw_counters::CounterSnapshot::kValidPapiL1Dcm),
                    "KPC snapshot must not mark PAPI fields valid");
            require(ld_snap.cycles > 0 && ld_snap.instructions > 0, "zero cycles or instructions");
            require(ld_snap.l1d_ld_miss > 1000, "expected >1000 L1D load misses on 32 MiB strided scan");
            require(ld_snap.l1d_tlb_miss > 0, "expected >0 L1D TLB misses on 32 MiB strided scan");
            require(timer.wall_ns() > 0.0 && timer.cpu_ns() > 0.0, "zero timer readings");

            // Store-miss interval
            run_store_kernel(buf);  // warm
            require(backend->start(), "start() failed (store)");
            run_store_kernel(buf);
            auto st_snap = backend->stop();
            require(st_snap.available, "stop() returned unavailable snapshot (store)");
            require(st_snap.l1d_st_miss > 1000, "expected >1000 L1D store misses on 32 MiB strided store");

            if (rot == 0) {
                base_ld_miss = ld_snap.l1d_ld_miss;
                base_st_miss = st_snap.l1d_st_miss;
                base_tlb_miss = ld_snap.l1d_tlb_miss;

                // 2. L1-resident negative control: same ~32k loads in 16 KiB must miss << 32 MiB scan.
                sink = sink + run_l1_resident_kernel(small_buf);  // warm into L1D
                require(backend->start(), "start() failed (L1-resident control)");
                sink = sink + run_l1_resident_kernel(small_buf);
                auto l1_snap = backend->stop();
                require(l1_snap.available, "stop() returned unavailable snapshot (L1-resident control)");
                require(l1_snap.l1d_ld_miss * 10 < base_ld_miss,
                        "L1-resident negative control did not drop l1d_ld_miss by >10x");
                std::cout << "l1_control l1d_ld_miss=" << l1_snap.l1d_ld_miss
                          << " vs 32MiB=" << base_ld_miss << "\n";
            } else {
                double ld_ratio = static_cast<double>(ld_snap.l1d_ld_miss) / static_cast<double>(base_ld_miss);
                double st_ratio = static_cast<double>(st_snap.l1d_st_miss) / static_cast<double>(base_st_miss);
                double tlb_ratio = static_cast<double>(ld_snap.l1d_tlb_miss) / static_cast<double>(base_tlb_miss);
                require(ld_ratio > 0.85 && ld_ratio < 1.15,
                        "kpc_rotate changed l1d_ld_miss by >15%");
                require(st_ratio > 0.85 && st_ratio < 1.15,
                        "kpc_rotate changed l1d_st_miss by >15%");
                require(tlb_ratio > 0.70 && tlb_ratio < 1.30,
                        "kpc_rotate changed l1d_tlb_miss by >30%");
            }

            std::cout << "rot=" << rot << " cycles=" << ld_snap.cycles
                      << " ins=" << ld_snap.instructions
                      << " l1d_ld_miss=" << ld_snap.l1d_ld_miss
                      << " l1d_st_miss=" << st_snap.l1d_st_miss
                      << " l1d_tlb_miss=" << ld_snap.l1d_tlb_miss << "\n";
        }

        // 3. Verify kpc_user_only=true initializes, surfaces configurable_user_only=true,
        //    and suppresses EL1 kernel misses during a syscall-heavy loop.
#ifdef __APPLE__
        uint64_t syscall_all_ld = 0;
        {
            hw_counters::CounterOptions opts;
            opts.kpc_user_only = false;
            auto backend = hw_counters::make_counter_backend(opts);
            require(backend->available(), "all-mode backend failed for user_only comparison");
            sink = sink + run_syscall_kernel(500);  // warm
            require(backend->start(), "start() failed (syscall all-mode)");
            sink = sink + run_syscall_kernel(10000);
            auto snap = backend->stop();
            require(snap.available, "stop() unavailable (syscall all-mode)");
            syscall_all_ld = snap.l1d_ld_miss;
        }
        {
            hw_counters::CounterOptions opts;
            opts.kpc_user_only = true;
            auto backend = hw_counters::make_counter_backend(opts);
            require(backend->available(), "kpc_user_only=true backend failed to initialize");
            require(backend->config().find("\"configurable_user_only\":true") != std::string::npos,
                    "config missing configurable_user_only:true");
            require(backend->start(), "start() failed with kpc_user_only=true");
            sink = sink + run_load_kernel(buf);
            auto load_snap = backend->stop();
            require(load_snap.available && load_snap.l1d_ld_miss > 1000,
                    "kpc_user_only=true load snapshot invalid");

            sink = sink + run_syscall_kernel(500);  // warm
            require(backend->start(), "start() failed (syscall user-only)");
            sink = sink + run_syscall_kernel(10000);
            auto sys_snap = backend->stop();
            require(sys_snap.available, "stop() unavailable (syscall user-only)");
            std::cout << "syscall_filter all_mode_ld=" << syscall_all_ld
                      << " user_only_ld=" << sys_snap.l1d_ld_miss << "\n";
            require(sys_snap.l1d_ld_miss < syscall_all_ld,
                    "kpc_user_only=true did not reduce EL1 syscall l1d_ld_miss");
        }
#endif

        std::cout << "hw-counters-kpc-test: PASS (sink=" << sink << ")\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "hw-counters-kpc-test FAIL: " << e.what() << "\n";
        return 1;
    }
}
