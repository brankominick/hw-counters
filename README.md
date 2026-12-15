# hw-counters

Small C++17 hardware performance counter and timer library (`hw_counters::ICounterBackend`, `hw_counters::Timer`) with explicit per-event fields and safe unprivileged fallback.

## Backends & Components

- **macOS Apple Silicon (`HW_COUNTERS_HAS_KPC`, arm64 only)**: loads `/System/Library/PrivateFrameworks/kperf.framework/kperf` via explicit `dlopen` (avoiding `dlopen(nullptr)` silent fallback), verifies `hw.cpufamily` against known Apple Silicon PMU tables, and fails closed on unrecognized chips:
  - Fixed counters: `cycles` (counter 0), `instructions` (counter 1).
  - Configurable counters (absolute counters 5–7):
    - **M1–M3 / A14–A17 Pro** (`/usr/share/kpep/{a14..a16,as1..as3}.plist`): `L1D_CACHE_MISS_LD_NONSPEC` (`0xbf`), `L1D_CACHE_MISS_ST_NONSPEC` (`0xc0`), `L1D_TLB_MISS_NONSPEC` (`0xc1`).
    - **M4 / A18** (`/usr/share/kpep/as4*.plist`): `0x8bf`, `0x8c0`, `0x8c1`.
  - `CounterOptions::kpc_user_only` applies `KPC_CFG_EL0A64EN` to the configurable counters only; fixed `cycles`/`instructions` remain all-mode on Apple Silicon (reported explicitly via `fixed_user_only: false` in `config()`). Default (`false`) counts EL0+EL1 uniformly across fixed and configurable counters.
  - `CounterOptions::kpc_rotate` rotates the 3 configurable events across counters 5–7 for counter-slot invariance checks.
  - Requires root (`sudo`) or the `com.apple.private.kpc` entitlement; falls back to `NullBackend` when unprivileged. Cleans up PMU counting and `dlclose`s `kperf` on destruction.
- **Linux PAPI (`HW_COUNTERS_HAS_PAPI`)**: reads `PAPI_TOT_CYC`, `PAPI_TOT_INS`, `PAPI_L1_DCM`, `PAPI_L2_DCM`, `PAPI_L3_TCM` (default domain `PAPI_DOM_USER`). Tracks per-event slot indices so unsupported events leave their field `0` without shifting subsequent counters, and reports only added events in `config()`.
- **Null (`NullBackend`)**: safe no-op fallback (`available() == false`, `config() == ""`).
- **Timer (`include/hw_counters/timer.h`)**: raw monotonic wall clock (`CLOCK_UPTIME_RAW` on macOS, `CLOCK_MONOTONIC_RAW` on Linux) bracketed inside calling-thread CPU time (`CLOCK_THREAD_CPUTIME_ID`) with compiler signal fences.

## Methodology Notes

- **Thread scope & safety**: Backend instances are single-threaded and measure only the calling thread (`kpc_get_thread_counters` / thread-bound PAPI event set). Do not call `start()`/`stop()` across different threads or share an instance concurrently. On macOS KPC, only one active backend instance is permitted per process (a second live instance falls back to `NullBackend`).
- **Syscall overhead**: Every `start()`/`stop()` traps into the kernel (`~1–5 µs` on macOS KPC). Short kernels (`< 100 µs`) should be batched in the caller so counter overhead stays negligible.
- **Core pinning**: This library does not pin threads to P-cores or specific CPUs; callers on heterogeneous chips (Apple Silicon P/E cores) should set QoS (`QOS_CLASS_USER_INTERACTIVE`) or CPU affinity and verify core placement separately.

## CMake Usage

As a submodule / subdirectory (CMake ≥ 3.21):

```cmake
add_subdirectory(deps/hw-counters EXCLUDE_FROM_ALL)
target_link_libraries(my-bench PRIVATE hw_counters::hw_counters)
```

Standalone build and tests (defaults to `Release`):

```bash
cmake -G Ninja -S . -B build
ninja -C build
# Standard unprivileged test suite (PAPI slot mapping, chip tables, Timer, fallback):
ctest --test-dir build -LE privileged --output-on-failure

# Privileged Apple Silicon hardware verification (requires root):
sudo ./build/hw-counters-kpc-test
```

## Authorship & Tooling Disclosure

This library was designed, directed, and verified by Brian Kominick while enrolled in an M.S. program at West Chester University. Large language model (LLM) coding assistants were used during development to assist with implementation and debugging, terminology and code refactoring, unit-test validation, documentation review, and peer-review-style critique. Behavior is verified directly against Apple Silicon hardware (`hw-counters-kpc-test`) and the unprivileged CTest suite. The author takes full responsibility for all code and claims in this repository.
