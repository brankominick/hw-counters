// result.h

#pragma once

#include <cstdint>

namespace hw_counters {

// Each field holds one named event, so a backend that cannot count an event leaves it 0
// instead of reporting a different event under the same name.
struct CounterSnapshot {
    static constexpr uint32_t kValidCycles       = 1u << 0;
    static constexpr uint32_t kValidInstructions = 1u << 1;
    static constexpr uint32_t kValidL1dLdMiss    = 1u << 2;
    static constexpr uint32_t kValidL1dStMiss    = 1u << 3;
    static constexpr uint32_t kValidL1dTlbMiss   = 1u << 4;
    static constexpr uint32_t kValidPapiL1Dcm    = 1u << 5;
    static constexpr uint32_t kValidPapiL2Dcm    = 1u << 6;
    static constexpr uint32_t kValidPapiL3Tcm    = 1u << 7;

    uint64_t cycles       = 0;
    uint64_t instructions = 0;
    uint64_t l1d_ld_miss  = 0;   // KPC: L1D_CACHE_MISS_LD_NONSPEC
    uint64_t l1d_st_miss  = 0;   // KPC: L1D_CACHE_MISS_ST_NONSPEC
    uint64_t l1d_tlb_miss = 0;   // KPC: L1D_TLB_MISS_NONSPEC
    uint64_t papi_l1_dcm  = 0;   // PAPI_L1_DCM
    uint64_t papi_l2_dcm  = 0;   // PAPI_L2_DCM
    uint64_t papi_l3_tcm  = 0;   // PAPI_L3_TCM
    uint32_t valid_mask   = 0;
    bool     available    = false;

    bool has(uint32_t bit) const { return available && (valid_mask & bit) != 0; }
};

}  // namespace hw_counters
