// macos_kpc_backend.h

#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>


#ifdef HW_COUNTERS_HAS_KPC
#include <atomic>
#include <cerrno>
#include <thread>
#include <dlfcn.h>
#include <sys/sysctl.h>
#include <unistd.h>
#endif

#include "hw_counters/counter_backend.h"

namespace hw_counters {

namespace detail {

struct KpcChipEvents {
    const char* family_label;
    std::array<uint64_t, 3> codes;      // l1d_ld_miss, l1d_st_miss, l1d_tlb_miss
    std::array<uint32_t, 3> counters;   // absolute counter numbers matching kpep counters_mask
};

// Verified against macOS /usr/share/kpep/{a14,a15,a16,as1,as2,as3,as4,as4-1,as4-2}.plist
// and <mach/machine.h> CPUFAMILY_ARM_* values.
// Unknown chips return nullptr so the backend fails instead of miscounting.
inline const KpcChipEvents* kpc_events_for_cpufamily(uint32_t cpufamily) {
    // M1–M3 & A14–A17 Pro: counters_mask = 0b11100000 (absolute counters 5, 6, 7).
    static constexpr KpcChipEvents kM1ToM3 = {
        "apple-m1-m3",
        {0x00bf, 0x00c0, 0x00c1},
        {7, 6, 5},
    };
    // M4 & A18 family: renumbered to 0x08bf..0x08c1, counters_mask = 0b11111100 (2..7).
    static constexpr KpcChipEvents kM4 = {
        "apple-m4",
        {0x08bf, 0x08c0, 0x08c1},
        {7, 6, 5},
    };

    switch (cpufamily) {
        case 0x1b588bb3u:  // CPUFAMILY_ARM_FIRESTORM_ICESTORM (M1 / A14)
        case 0xda33d83du:  // CPUFAMILY_ARM_BLIZZARD_AVALANCHE (M2 / A15)
        case 0x8765edeau:  // CPUFAMILY_ARM_EVEREST_SAWTOOTH   (A16)
        case 0xfa33415eu:  // CPUFAMILY_ARM_IBIZA              (M3)
        case 0x2876f5b5u:  // CPUFAMILY_ARM_COLL               (A17 Pro)
        case 0x5f4dea93u:  // CPUFAMILY_ARM_LOBOS              (M3 Pro)
        case 0x72015832u:  // CPUFAMILY_ARM_PALMA              (M3 Max)
            return &kM1ToM3;
        case 0x6f5129acu:  // CPUFAMILY_ARM_DONAN              (M4)
        case 0x17d5b93au:  // CPUFAMILY_ARM_BRAVA              (M4 Pro / Max)
        case 0x75d4acb9u:  // CPUFAMILY_ARM_TAHITI             (A18 Pro)
        case 0x204526d0u:  // CPUFAMILY_ARM_TUPAI              (A18)
            return &kM4;
        default:
            return nullptr;
    }
}

}  // namespace detail

#ifdef HW_COUNTERS_HAS_KPC

// kpc/kperf symbols live in the kperf private framework on macOS.
// Load kperf explicitly via dlopen/dlsym so the binary runs cleanly on
// unprivileged or virtualized systems and falls back to NullBackend.

// kpc counter class masks
static constexpr uint32_t KPC_CLASS_FIXED_MASK        = (1u << 0);
static constexpr uint32_t KPC_CLASS_CONFIGURABLE_MASK = (1u << 1);

// The kpc_* symbols live in the kperf private framework, not in libSystem, so
// dlopen(nullptr) does not find them unless the binary links kperf.
static constexpr const char* KPERF_PATH = "/System/Library/PrivateFrameworks/kperf.framework/kperf";

#ifdef __aarch64__
// Mode-enable bit for AArch64 EL0 in a configurable counter's config word (XNU osfmk/arm64/kpc.c).
// A non-zero word with no mode bits set counts in all privilege modes (EL0 + EL1).
// Note: Apple Silicon fixed counters (cycles=0, instructions=1) are hardwired; kpc_set_config
// does not accept mode filtering on FIXED|CONFIGURABLE, so kpc_user_only filters configurable
// counters only (reported explicitly as fixed_user_only=false in config()).
static constexpr uint64_t KPC_CFG_EL0A64EN = 0x20000;
#endif

class MacosKpcBackend : public ICounterBackend {
public:
    explicit MacosKpcBackend(const CounterOptions& options = {}) : options_(options) {
#ifndef __aarch64__
        if (options_.verbose)
            std::cerr << "[kpc] this backend counts L1D events on arm64 only\n";
        return;
#else
        uint32_t cpufamily = 0;
        size_t family_size = sizeof(cpufamily);
        if (sysctlbyname("hw.cpufamily", &cpufamily, &family_size, nullptr, 0) != 0) {
            const int err = errno;
            if (options_.verbose) {
                std::cerr << "[kpc] sysctlbyname(hw.cpufamily) failed\n"
                          << "errno=" << err << " (" << std::strerror(err) << ")\n";
            }
            return;
        }
        chip_events_ = detail::kpc_events_for_cpufamily(cpufamily);
        if (!chip_events_) {
            char hex[16];
            std::snprintf(hex, sizeof hex, "0x%08x", cpufamily);
            if (options_.verbose) {
                std::cerr << "[kpc] unsupported Apple Silicon hw.cpufamily=" << hex
                          << "; refusing to guess event codes\n";
            }
            return;
        }

        handle_ = dlopen(KPERF_PATH, RTLD_LAZY | RTLD_LOCAL);
        if (!handle_) {
            const char* err = dlerror();
            if (options_.verbose)
                std::cerr << "[kpc] cannot load " << KPERF_PATH << ": "
                          << (err ? err : "unknown error") << "\n";
            return;
        }

        fn_kpc_get_thread_counters_ = reinterpret_cast<int(*)(int, uint32_t, uint64_t*)>(
            dlsym(handle_, "kpc_get_thread_counters"));
        fn_kpc_set_counting_ = reinterpret_cast<int(*)(uint32_t)>(
            dlsym(handle_, "kpc_set_counting"));
        fn_kpc_set_thread_counting_ = reinterpret_cast<int(*)(uint32_t)>(
            dlsym(handle_, "kpc_set_thread_counting"));
        fn_kpc_set_config_ = reinterpret_cast<int(*)(uint32_t, void*)>(
            dlsym(handle_, "kpc_set_config"));
        fn_kpc_get_counter_count_ = reinterpret_cast<uint32_t(*)(uint32_t)>(
            dlsym(handle_, "kpc_get_counter_count"));
        fn_kpc_get_config_count_ = reinterpret_cast<uint32_t(*)(uint32_t)>(
            dlsym(handle_, "kpc_get_config_count"));
        fn_kpc_force_all_ctrs_set_ = reinterpret_cast<int(*)(int)>(
            dlsym(handle_, "kpc_force_all_ctrs_set"));
        fn_kpc_cpu_string_ = reinterpret_cast<int(*)(char*, size_t)>(
            dlsym(handle_, "kpc_cpu_string"));

        if (!fn_kpc_get_thread_counters_ || !fn_kpc_set_counting_ ||
            !fn_kpc_set_thread_counting_ || !fn_kpc_set_config_ ||
            !fn_kpc_get_counter_count_) {
            if (options_.verbose)
                std::cerr << "[kpc] missing required kpc_* symbols in " << KPERF_PATH << "\n";
            teardown();
            return;
        }
        if (active_instance_.exchange(true, std::memory_order_acq_rel)) {
            if (options_.verbose)
                std::cerr << "[kpc] another MacosKpcBackend instance is already active\n";
            teardown();
            return;
        }
        owns_global_ = true;

        if (fn_kpc_cpu_string_) {
            char buf[128] = {};
            if (fn_kpc_cpu_string_(buf, sizeof buf) > 0) cpu_string_ = buf;
        }

        // Request ownership of all configurable counters if supported (requires root)
        // so that counts reflect unlocked PMU
        if (fn_kpc_force_all_ctrs_set_) {
            if (int rc = fn_kpc_force_all_ctrs_set_(1); rc == 0) {
                forced_all_ctrs_ = true;
            } else {
                const int err = errno;
                if (options_.verbose) {
                    std::cerr << "[kpc] kpc_force_all_ctrs_set(1) failed (rc=" << rc
                              << ", errno=" << err << ": " << std::strerror(err) << ")\n";
                }
            }
        }

        n_fixed_ = fn_kpc_get_counter_count_(KPC_CLASS_FIXED_MASK);
        n_cfg_   = fn_kpc_get_counter_count_(KPC_CLASS_CONFIGURABLE_MASK);
        if (n_fixed_ < 2 || n_fixed_ > kCounterCount || n_cfg_ > kCounterCount - n_fixed_) {
            if (options_.verbose) {
                std::cerr << "[kpc] unexpected counter counts (n_fixed=" << n_fixed_
                          << ", n_cfg=" << n_cfg_ << ", max=" << kCounterCount << ")\n";
            }
            teardown();
            return;
        }

        const uint32_t cfg_words = fn_kpc_get_config_count_
            ? fn_kpc_get_config_count_(KPC_CLASS_CONFIGURABLE_MASK)
            : n_cfg_;
        if (cfg_words < n_cfg_) {
            if (options_.verbose) 
                std::cerr << "[kpc] config count " << cfg_words << " < n_cfg " << n_cfg_ << "\n";
            teardown();
            return;
        }

        // Event k goes to counter chip_events_->counters[(k + rotate) mod 3].
        // With rotate 0: load-miss in counter 7, store-miss in 6, TLB-miss in 5.
        const int rotation =
            ((options_.kpc_rotate % static_cast<int>(kEvents)) + static_cast<int>(kEvents))
            % static_cast<int>(kEvents);
        const uint64_t modes = options_.kpc_user_only ? KPC_CFG_EL0A64EN : 0;
        std::vector<uint64_t> cfg_config(cfg_words, 0);
        for (uint32_t event_idx = 0; event_idx < kEvents; ++event_idx) {
            const uint32_t counter = chip_events_->counters[
                (event_idx + static_cast<uint32_t>(rotation)) % kEvents];
            if (counter < n_fixed_ || counter - n_fixed_ >= n_cfg_) {
                if (options_.verbose) {
                    std::cerr << "[kpc] counter " << counter << " is not configurable (n_fixed=" 
                              << n_fixed_ << ", n_cfg=" << n_cfg_ << ")\n";
                }
                teardown();
                return;
            }
            index_[event_idx] = counter - n_fixed_;
            cfg_config[index_[event_idx]] = chip_events_->codes[event_idx] | modes;
        }

        if (int rc = fn_kpc_set_config_(KPC_CLASS_CONFIGURABLE_MASK, cfg_config.data()); rc != 0) {
            if (options_.verbose) {
                const int error = errno;
                std::cerr << "[kpc] kpc_set_config failed (rc=" << rc
                          << ", n_fixed=" << n_fixed_ << ", n_cfg=" << n_cfg_ << ")"
                          << (geteuid() != 0 ? " (not running as root)"
                                             : " (an L1D event code may be wrong for this chip)")
                          << "\n"
                          << "errno=" << error << " (" << std::strerror(error) << ")\n";
            }
            teardown();
            return;
        }

        const uint32_t classes = KPC_CLASS_FIXED_MASK | KPC_CLASS_CONFIGURABLE_MASK;
        if (fn_kpc_set_counting_(classes) != 0) {
            const int err = errno;
            if (options_.verbose) {
                std::cerr << "[kpc] kpc_set_counting failed"
                          << " (hardware counters require root or com.apple.private.kpc entitlement)\n"
                          << "errno=" << err << " (" << std::strerror(err) << ")\n";
            }
            teardown();
            return;
        }
        counting_enabled_ = true;

        if (fn_kpc_set_thread_counting_(classes) != 0) {
            const int err = errno;
            if (options_.verbose) {
                std::cerr << "[kpc] kpc_set_thread_counting failed\n"
                          << "errno=" << err << " (" << std::strerror(err) << ")\n";
            }
            teardown();
            return;
        }
        thread_counting_enabled_ = true;

        // Force a kernel block/reschedule so XNU loads the newly configured PMCs
        // onto this thread's core, then verify configurable counters actually tick.
        // 512 KiB exceeds M1–M4 P-core L1D (128–192 KiB); pseudo-random stride
        // to resist hardware stride prefetching
        constexpr size_t kProbeLines = 4096;  // 4096 * 128 B = 512 KiB
        std::vector<uint8_t> probe(kProbeLines * 128, 1);
        volatile uint64_t probe_sink = 0;
        bool activated = false;
        for (int attempt = 0; attempt < 5; ++attempt) {
            usleep(attempt == 0 ? 1000 : 2000);
            uint64_t b[kCounterCount] = {};
            uint64_t a[kCounterCount] = {};
            if (fn_kpc_get_thread_counters_(0, kCounterCount, b) != 0) 
                continue;
            size_t idx = 0;
            for (size_t step = 0; step < kProbeLines; ++step) {
                probe_sink = probe_sink + probe[idx * 128];
                idx = (idx + 997) % kProbeLines;  // visits each line in cache non-sequentially (resist prefetching)
            }
            if (fn_kpc_get_thread_counters_(0, kCounterCount, a) != 0) 
                continue;
            const uint32_t ld_slot = n_fixed_ + index_[0];
            if (a[0] > b[0] && ld_slot < kCounterCount && a[ld_slot] > b[ld_slot]) {
                activated = true;
                break;
            }
        }
        if (!activated) {
            if (options_.verbose)
                std::cerr << "[kpc] configurable counters stayed 0 after activation probe\n";
            teardown();
            return;
        }
        initialized_ = true;

        if (options_.verbose) {
            std::cerr << "[kpc] initialized (" << chip_events_->family_label
                      << "): n_fixed=" << n_fixed_ << ", n_cfg=" << n_cfg_ << "\n";
        }
#endif
    }

    ~MacosKpcBackend() override {
        teardown();
    }

    MacosKpcBackend(const MacosKpcBackend&) = delete;
    MacosKpcBackend& operator=(const MacosKpcBackend&) = delete;

    bool start() override {
        if (!initialized_ || running_)
            return false;
        if (fn_kpc_get_thread_counters_(0, kCounterCount, before_) != 0)
            return false;
        start_tid_ = std::this_thread::get_id();
        running_ = true;
        return true;
    }

    CounterSnapshot stop() override {
        if (!initialized_ || !running_) 
            return {};
        if (std::this_thread::get_id() != start_tid_) {
            if (options_.verbose)
                std::cerr << "[kpc] stop() called on a different thread than start()\n";
            return {};
        }
        running_ = false;
        uint64_t after[kCounterCount] = {};
        if (fn_kpc_get_thread_counters_(0, kCounterCount, after) != 0) return {};

        auto checked_delta = [&](uint32_t slot, uint64_t& out) -> bool {
            if (slot >= kCounterCount || after[slot] < before_[slot]) return false;
            out = after[slot] - before_[slot];
            return true;
        };

        CounterSnapshot snapshot;
        if (!checked_delta(0, snapshot.cycles) ||
            !checked_delta(1, snapshot.instructions) ||
            !checked_delta(n_fixed_ + index_[0], snapshot.l1d_ld_miss) ||
            !checked_delta(n_fixed_ + index_[1], snapshot.l1d_st_miss) ||
            !checked_delta(n_fixed_ + index_[2], snapshot.l1d_tlb_miss)) {
            return {};
        }
        snapshot.valid_mask = CounterSnapshot::kValidCycles |
                              CounterSnapshot::kValidInstructions |
                              CounterSnapshot::kValidL1dLdMiss |
                              CounterSnapshot::kValidL1dStMiss |
                              CounterSnapshot::kValidL1dTlbMiss;
        snapshot.available = true;
        return snapshot;
    }

    std::string name()      const override { return "macos_kpc"; }
    bool        available() const override { return initialized_; }

    std::string config() const override {
        if (!initialized_ || !chip_events_) return "";
        static const char* const fields[kEvents] = {"l1d_ld_miss", "l1d_st_miss", "l1d_tlb_miss"};
        static const char* const events[kEvents] = {"L1D_CACHE_MISS_LD_NONSPEC", "L1D_CACHE_MISS_ST_NONSPEC",
                                                    "L1D_TLB_MISS_NONSPEC"};
        std::ostringstream out;
        out << "{\"framework\":\"" << KPERF_PATH
            << "\",\"chip_family\":\"" << chip_events_->family_label
            << "\",\"cpu_string\":\"" << json_escape(cpu_string_)
            << "\",\"n_fixed\":" << n_fixed_
            << ",\"n_configurable\":" << n_cfg_
            << ",\"user_only\":" << (options_.kpc_user_only ? "true" : "false")
            << ",\"fixed_user_only\":false"
            << ",\"configurable_user_only\":" << (options_.kpc_user_only ? "true" : "false")
            << ",\"rotate\":" << options_.kpc_rotate
            << ",\"fixed\":[{\"field\":\"cycles\",\"counter\":0},{\"field\":\"instructions\",\"counter\":1}]"
            << ",\"configurable\":[";
        for (uint32_t event_idx = 0; event_idx < kEvents; ++event_idx) {
            char code[16];
            std::snprintf(code, sizeof code, "0x%llx",
                          static_cast<unsigned long long>(chip_events_->codes[event_idx]));
            out << (event_idx ? "," : "") << "{\"field\":\"" << fields[event_idx] << "\",\"event\":\""
                << events[event_idx] << "\",\"code\":\"" << code << "\",\"counter\":" << (n_fixed_ + index_[event_idx])
                << ",\"configurable_index\":" << index_[event_idx] << "}";
        }
        out << "]}";
        return out.str();
    }

private:
    static std::string json_escape(const std::string& s) {
        std::string out;
        out.reserve(s.size());
        for (unsigned char c : s) {
            switch (c) {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b";  break;
                case '\f': out += "\\f";  break;
                case '\n': out += "\\n";  break;
                case '\r': out += "\\r";  break;
                case '\t': out += "\\t";  break;
                default:
                    if (c < 0x20) {
                        char buf[7];
                        std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
                        out += buf;
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
        return out;
    }

    void teardown() {
        if (thread_counting_enabled_ && fn_kpc_set_thread_counting_) {
            fn_kpc_set_thread_counting_(0);
            thread_counting_enabled_ = false;
        }
        if (counting_enabled_ && fn_kpc_set_counting_) {
            fn_kpc_set_counting_(0);
            counting_enabled_ = false;
        }
        if (forced_all_ctrs_ && fn_kpc_force_all_ctrs_set_) {
            fn_kpc_force_all_ctrs_set_(0);
            forced_all_ctrs_ = false;
        }
        if (handle_) {
            dlclose(handle_);
            handle_ = nullptr;
        }
        initialized_ = false;
        running_ = false;
        if (owns_global_) {
            owns_global_ = false;
            active_instance_.store(false, std::memory_order_release);
        }
    }

    std::thread::id start_tid_{};
    inline static std::atomic<bool> active_instance_{false};
    bool owns_global_ = false;

    static constexpr uint32_t kCounterCount = 32;  // kpc returns up to 32 slots
    static constexpr uint32_t kEvents = 3;

    CounterOptions options_;
    const detail::KpcChipEvents* chip_events_ = nullptr;
    std::string cpu_string_;
    void*    handle_                  = nullptr;
    bool     initialized_             = false;
    bool     running_                 = false;
    bool     counting_enabled_        = false;
    bool     thread_counting_enabled_ = false;
    bool     forced_all_ctrs_         = false;
    uint32_t n_fixed_                 = 0;
    uint32_t n_cfg_                   = 0;
    uint32_t index_[kEvents]          = {};
    uint64_t before_[kCounterCount]   = {};

    int      (*fn_kpc_get_thread_counters_)(int, uint32_t, uint64_t*) = nullptr;
    int      (*fn_kpc_set_counting_)(uint32_t)                        = nullptr;
    int      (*fn_kpc_set_thread_counting_)(uint32_t)                 = nullptr;
    int      (*fn_kpc_set_config_)(uint32_t, void*)                   = nullptr;
    uint32_t (*fn_kpc_get_counter_count_)(uint32_t)                   = nullptr;
    uint32_t (*fn_kpc_get_config_count_)(uint32_t)                    = nullptr;
    int      (*fn_kpc_force_all_ctrs_set_)(int)                       = nullptr;
    int      (*fn_kpc_cpu_string_)(char*, size_t)                     = nullptr;
};

#endif  // HW_COUNTERS_HAS_KPC

}  // namespace hw_counters
