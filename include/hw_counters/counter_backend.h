// counter_backend.h

#pragma once

#include <memory>
#include <string>

#include "hw_counters/result.h"

namespace hw_counters {

// Backend options. KPC reads all fields; PAPI defaults to PAPI_DOM_USER and ignores KPC-specific
// options; NullBackend ignores all fields.
struct CounterOptions {
    bool kpc_user_only = false;   // KPC: count configurable events in EL0 only (fixed counters remain all-mode)
    int  kpc_rotate    = 0;       // KPC: rotate the event -> counter assignment by this many positions
    bool verbose       = false;   // print routine initialization diagnostics to stderr
};

class ICounterBackend {
public:
    virtual ~ICounterBackend() = default;
    virtual bool            start()        = 0;
    virtual CounterSnapshot stop()         = 0;
    virtual std::string     name()   const = 0;
    virtual bool            available() const = 0;
    // JSON object describing what is counted and where, or "" if nothing is.
    virtual std::string     config() const = 0;
};

// Factory: selects backend at compile time based on HW_COUNTERS_HAS_PAPI / HW_COUNTERS_HAS_KPC.
// Returns NullBackend when neither is defined or initialization fails.
std::unique_ptr<ICounterBackend> make_counter_backend(const CounterOptions& options = {});

}  // namespace hw_counters
