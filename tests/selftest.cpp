#include <array>
#include <cstdlib>
#include <iostream>
#include <string>

#include "hw_counters/counter_backend.h"
#include "hw_counters/timer.h"
#include "backends/macos_kpc_backend.h"
#include "backends/papi_backend.h"

namespace {

void require(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "hw-counters-selftest FAIL: " << msg << "\n";
        std::exit(1);
    }
}

void test_papi_slot_mapping() {
    // All 5 events present.
    {
        const std::array<int, 5> slots = {0, 1, 2, 3, 4};
        const long long values[5] = {100, 200, 30, 40, 50};
        auto snap = hw_counters::detail::unpack_papi_values(slots, values, 5);
        require(snap.available, "all-present PAPI snapshot should be available");
        require(snap.has(hw_counters::CounterSnapshot::kValidCycles) &&
                snap.has(hw_counters::CounterSnapshot::kValidInstructions) &&
                snap.has(hw_counters::CounterSnapshot::kValidPapiL1Dcm) &&
                snap.has(hw_counters::CounterSnapshot::kValidPapiL2Dcm) &&
                snap.has(hw_counters::CounterSnapshot::kValidPapiL3Tcm),
                "all-present PAPI valid_mask missing expected bits");
        require(!snap.has(hw_counters::CounterSnapshot::kValidL1dLdMiss),
                "PAPI snapshot must not mark KPC fields valid");
        require(snap.cycles == 100 && snap.instructions == 200, "PAPI fixed fields mismatch");
        require(snap.papi_l1_dcm == 30 && snap.papi_l2_dcm == 40 && snap.papi_l3_tcm == 50,
                "PAPI cache fields mismatch");
        const std::string cfg = hw_counters::detail::format_papi_config(slots);
        require(cfg.find("PAPI_L1_DCM") != std::string::npos &&
                cfg.find("PAPI_L3_TCM") != std::string::npos,
                "PAPI config missing expected events");
    }

    // Sparse failure: PAPI_L1_DCM (index 2) failed to add; dense values[] has only 4 entries.
    // L2 and L3 must land in their own fields instead of shifting into papi_l1_dcm.
    {
        const std::array<int, 5> slots = {0, 1, -1, 2, 3};
        const long long values[4] = {100, 200, 40, 50};
        auto snap = hw_counters::detail::unpack_papi_values(slots, values, 4);
        require(snap.available, "sparse PAPI snapshot should be available");
        require(snap.has(hw_counters::CounterSnapshot::kValidCycles) &&
                snap.has(hw_counters::CounterSnapshot::kValidInstructions) &&
                !snap.has(hw_counters::CounterSnapshot::kValidPapiL1Dcm) &&
                snap.has(hw_counters::CounterSnapshot::kValidPapiL2Dcm) &&
                snap.has(hw_counters::CounterSnapshot::kValidPapiL3Tcm),
                "sparse PAPI valid_mask mismatch");
        require(snap.cycles == 100 && snap.instructions == 200, "sparse PAPI fixed fields mismatch");
        require(snap.papi_l1_dcm == 0, "missing PAPI_L1_DCM must stay 0");
        require(snap.papi_l2_dcm == 40, "PAPI_L2_DCM shifted into wrong field");
        require(snap.papi_l3_tcm == 50, "PAPI_L3_TCM shifted into wrong field");
        const std::string cfg = hw_counters::detail::format_papi_config(slots);
        require(cfg.find("PAPI_L1_DCM") == std::string::npos, "missing event listed in config()");
        require(cfg.find("PAPI_L2_DCM") != std::string::npos &&
                cfg.find("PAPI_L3_TCM") != std::string::npos,
                "present events missing from config()");
    }

    // Zero added events or negative counter value -> unavailable.
    {
        const std::array<int, 5> none = {-1, -1, -1, -1, -1};
        const long long dummy[1] = {0};
        require(!hw_counters::detail::unpack_papi_values(none, dummy, 0).available,
                "0 added PAPI events must be unavailable");

        const std::array<int, 5> slots = {0, -1, -1, -1, -1};
        const long long neg[1] = {-5};
        require(!hw_counters::detail::unpack_papi_values(slots, neg, 1).available,
                "negative PAPI reading must be unavailable");
    }
}

void test_kpc_chip_tables() {
    const auto* m1 = hw_counters::detail::kpc_events_for_cpufamily(0x1b588bb3u);
    const auto* m2 = hw_counters::detail::kpc_events_for_cpufamily(0xda33d83du);
    const auto* m3 = hw_counters::detail::kpc_events_for_cpufamily(0xfa33415eu);
    const auto* m4 = hw_counters::detail::kpc_events_for_cpufamily(0x6f5129acu);
    const auto* unknown = hw_counters::detail::kpc_events_for_cpufamily(0xdeadbeefu);

    require(m1 && m2 && m3 && m4, "M1-M4 CPU families must resolve");
    require(m1->codes[0] == 0x00bf && m3->codes[0] == 0x00bf && m3->codes[2] == 0x00c1,
            "M1-M3 event codes mismatch");
    require(m4->codes[0] == 0x08bf && m4->codes[1] == 0x08c0 && m4->codes[2] == 0x08c1,
            "M4 event codes mismatch");
    require(unknown == nullptr, "unknown CPU family must fail closed (nullptr)");
}

void test_timer_behavior() {
    hw_counters::Timer unstopped;
    require(!unstopped.valid(), "unstarted Timer must not be valid");
    require(unstopped.wall_ns() == 0.0 && unstopped.cpu_ns() == 0.0,
            "unstarted Timer must read 0.0");

    hw_counters::Timer timer;
    timer.start();
    require(!timer.valid(), "started-but-unstopped Timer must not be valid");
    volatile uint64_t acc = 0;
    for (int i = 0; i < 50000; ++i) acc = acc + static_cast<uint64_t>(i);
    timer.stop();
    require(timer.valid(), "stopped Timer must be valid");
    require(timer.wall_ns() > 0.0, "Timer wall_ns must be strictly positive");
    require(timer.cpu_ns() > 0.0, "Timer cpu_ns must be strictly positive");
    (void)acc;
}

}  // namespace

int main() {
    hw_counters::CounterSnapshot zero;
    require(!zero.available, "default CounterSnapshot must be unavailable");
    require(zero.valid_mask == 0 && !zero.has(hw_counters::CounterSnapshot::kValidCycles),
            "default CounterSnapshot valid_mask must be 0");
    require(zero.cycles == 0 && zero.instructions == 0, "default fixed fields must be 0");
    require(zero.l1d_ld_miss == 0 && zero.l1d_st_miss == 0 && zero.l1d_tlb_miss == 0,
            "default KPC fields must be 0");
    require(zero.papi_l1_dcm == 0 && zero.papi_l2_dcm == 0 && zero.papi_l3_tcm == 0,
            "default PAPI fields must be 0");

    test_papi_slot_mapping();
    test_kpc_chip_tables();
    test_timer_behavior();

    hw_counters::CounterOptions opts;
    opts.kpc_user_only = false;
    opts.kpc_rotate = 1;
    opts.verbose = false;
    auto backend = hw_counters::make_counter_backend(opts);
    require(backend != nullptr, "make_counter_backend must never return null");
    require(!backend->name().empty(), "backend name must be non-empty");

    // Calling stop() without start() must return available=false.
    require(!backend->stop().available, "stop() before start() must be unavailable");

    // Run two back-to-back intervals to verify repeated delta measurements.
    volatile uint64_t sink = 0;
    for (int iter = 0; iter < 2; ++iter) {
        const bool started = backend->start();
        require(started, "backend->start() failed");
        hw_counters::Timer timer;
        timer.start();
        for (int idx = 0; idx < 20000; ++idx) sink = sink + static_cast<uint64_t>(idx);
        timer.stop();
        auto snap = backend->stop();
        require(timer.wall_ns() >= 0.0 && timer.cpu_ns() >= 0.0, "timer readings negative");

        if (backend->available()) {
            require(snap.available, "available backend returned unavailable snapshot");
            require(!backend->config().empty(), "available backend returned empty config()");
            if (snap.has(hw_counters::CounterSnapshot::kValidCycles))
                require(snap.cycles > 0, "available backend reported 0 cycles");
            if (snap.has(hw_counters::CounterSnapshot::kValidInstructions))
                require(snap.instructions > 0, "available backend reported 0 instructions");
        } else {
            require(backend->name() == "null", "unavailable fallback must be NullBackend");
            require(!snap.available, "NullBackend snapshot must be unavailable");
            require(backend->config().empty(), "NullBackend config() must be empty");
        }
    }

    std::cout << "hw-counters-selftest: backend=" << backend->name()
              << " available=" << (backend->available() ? "true" : "false")
              << " sink=" << sink << "\n";
    return 0;
}
