// counter_backend.cpp

#include <exception>
#include <iostream>

#include "hw_counters/counter_backend.h"

#include "backends/null_backend.h"

#ifdef HW_COUNTERS_HAS_PAPI
#include "backends/papi_backend.h"
#endif

#ifdef HW_COUNTERS_HAS_KPC
#include "backends/macos_kpc_backend.h"
#endif

namespace hw_counters {

std::unique_ptr<ICounterBackend> make_counter_backend(const CounterOptions& options) {
#if defined(HW_COUNTERS_HAS_PAPI)
    try {
        return std::make_unique<PapiBackend>(options);
    } catch (const std::exception& e) {
        if (options.verbose) 
            std::cerr << "[papi] init failed: " << e.what() << "\n";
    } catch (...) {
        if (options.verbose)
            std::cerr << "[papi] init failed (unknown exception)\n";
    }
#elif defined(HW_COUNTERS_HAS_KPC)
    auto backend = std::make_unique<MacosKpcBackend>(options);
    if (backend->available()) return backend;
    // KPC init failed; fall through to null
#else
    (void)options;
#endif
    return std::make_unique<NullBackend>();
}

}  // namespace hw_counters
