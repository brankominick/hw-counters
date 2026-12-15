// null_backend.h

#pragma once

#include "hw_counters/counter_backend.h"

namespace hw_counters {

class NullBackend : public ICounterBackend {
public:
    bool            start()        override { return true; }
    CounterSnapshot stop()         override { return {}; }   // available=false (default)
    std::string     name()         const override { return "null"; }
    bool            available()    const override { return false; }
    std::string     config()       const override { return ""; }
};

}  // namespace hw_counters
