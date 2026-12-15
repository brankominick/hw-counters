// papi_backend.h

#pragma once

#include <array>
#include <cstdint>
#include <sstream>
#include <string>

#ifdef HW_COUNTERS_HAS_PAPI
#include <papi.h>
#include <stdexcept>
#endif

#include "hw_counters/counter_backend.h"

namespace hw_counters {

// Pure mapping helpers exposed outside HW_COUNTERS_HAS_PAPI so unit tests can verify
// sparse slot unpacking and JSON config generation without libpapi installed.
namespace detail {

inline constexpr std::size_t kPapiEventCount = 5;

inline constexpr std::array<const char*, kPapiEventCount> kPapiEventNames = {
    "PAPI_TOT_CYC", "PAPI_TOT_INS", "PAPI_L1_DCM", "PAPI_L2_DCM", "PAPI_L3_TCM"
};

// Unpacks dense PAPI_stop values[] into explicit CounterSnapshot fields using
// per-event slot indices (-1 means the event was not added and remains 0).
// Returns available=false if any added slot produced a negative reading.
inline CounterSnapshot unpack_papi_values(const std::array<int, kPapiEventCount>& slots,
                                          const long long* values,
                                          int added_count) {
    if (added_count <= 0 || values == nullptr) return {};

    CounterSnapshot snapshot;
    auto read_slot = [&](std::size_t idx, uint64_t& dst, uint32_t bit) -> bool {
        const int s = slots[idx];
        if (s < 0) 
            return true;
        if (s >= added_count || values[s] < 0) 
            return false;
        dst = static_cast<uint64_t>(values[s]);
        snapshot.valid_mask |= bit;
        return true;
    };

    if (!read_slot(0, snapshot.cycles, CounterSnapshot::kValidCycles) ||
        !read_slot(1, snapshot.instructions, CounterSnapshot::kValidInstructions) ||
        !read_slot(2, snapshot.papi_l1_dcm, CounterSnapshot::kValidPapiL1Dcm) ||
        !read_slot(3, snapshot.papi_l2_dcm, CounterSnapshot::kValidPapiL2Dcm) ||
        !read_slot(4, snapshot.papi_l3_tcm, CounterSnapshot::kValidPapiL3Tcm)) {
        return {};
    }
    if (snapshot.valid_mask == 0) return {};
    snapshot.available = true;
    return snapshot;
}

inline std::string format_papi_config(const std::array<int, kPapiEventCount>& slots) {
    std::ostringstream out;
    out << "{\"domain\":\"PAPI_DOM_USER\",\"events\":[";
    bool first = true;
    for (std::size_t i = 0; i < kPapiEventCount; ++i) {
        if (slots[i] < 0) continue;
        if (!first) out << ",";
        out << "\"" << kPapiEventNames[i] << "\"";
        first = false;
    }
    out << "]}";
    return out.str();
}

}  // namespace detail

#ifdef HW_COUNTERS_HAS_PAPI

class PapiBackend : public ICounterBackend {
public:
    explicit PapiBackend(const CounterOptions& options = {}) {
        (void)options;
        if (PAPI_library_init(PAPI_VER_CURRENT) != PAPI_VER_CURRENT)
            throw std::runtime_error("PAPI_library_init failed");

        if (PAPI_create_eventset(&event_set_) != PAPI_OK)
            throw std::runtime_error("PAPI_create_eventset failed");

        if (PAPI_assign_eventset_component(event_set_, 0) != PAPI_OK) {
            PAPI_destroy_eventset(&event_set_);
            event_set_ = PAPI_NULL;
            throw std::runtime_error("PAPI_assign_eventset_component failed");
        }

        PAPI_option_t dom_opt{};
        dom_opt.domain.eventset = event_set_;
        dom_opt.domain.domain = PAPI_DOM_USER;
        if (PAPI_set_opt(PAPI_DOMAIN, &dom_opt) != PAPI_OK) {
            PAPI_destroy_eventset(&event_set_);
            event_set_ = PAPI_NULL;
            throw std::runtime_error("PAPI_set_opt(PAPI_DOMAIN, PAPI_DOM_USER) failed");
        }
        
        // Add each supported event and record its dense slot index in values[].
        slots_.fill(-1);
        for (std::size_t i = 0; i < detail::kPapiEventCount; ++i) {
            if (PAPI_add_event(event_set_, kEvents[i]) == PAPI_OK) {
                slots_[i] = added_count_++;
            }
        }
        if (added_count_ == 0) {
            PAPI_cleanup_eventset(event_set_);
            PAPI_destroy_eventset(&event_set_);
            event_set_ = PAPI_NULL;
            throw std::runtime_error("PAPI_add_event failed for all requested events");
        }
        initialized_ = true;
    }

    ~PapiBackend() override {
        if (initialized_) {
            if (running_) {
                long long discard[detail::kPapiEventCount] = {};
                PAPI_stop(event_set_, discard);
                running_ = false;
            }
            PAPI_cleanup_eventset(event_set_);
            PAPI_destroy_eventset(&event_set_);
        }
    }

    PapiBackend(const PapiBackend&) = delete;
    PapiBackend& operator=(const PapiBackend&) = delete;

    bool start() override {
        if (!initialized_ || running_) return false;
        if (PAPI_start(event_set_) != PAPI_OK) return false;
        running_ = true;
        return true;
    }

    CounterSnapshot stop() override {
        if (!initialized_ || !running_) return {};
        long long values[detail::kPapiEventCount] = {};
        const int rc = PAPI_stop(event_set_, values);
        running_ = false;
        if (rc != PAPI_OK) return {};
        return detail::unpack_papi_values(slots_, values, added_count_);
    }

    std::string name()      const override { return "papi"; }
    bool        available() const override { return initialized_; }
    std::string config()    const override {
        return initialized_ ? detail::format_papi_config(slots_) : "";
    }

private:
    int  event_set_   = PAPI_NULL;
    bool initialized_ = false;
    bool running_     = false;
    int  added_count_ = 0;
    std::array<int, detail::kPapiEventCount> slots_ = {};

    static constexpr int kEvents[detail::kPapiEventCount] = {
        static_cast<int>(PAPI_TOT_CYC), 
        static_cast<int>(PAPI_TOT_INS), 
        static_cast<int>(PAPI_L1_DCM), 
        static_cast<int>(PAPI_L2_DCM), 
        static_cast<int>(PAPI_L3_TCM)
    };
};

#endif  // HW_COUNTERS_HAS_PAPI

}  // namespace hw_counters
