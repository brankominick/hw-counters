cmake_minimum_required(VERSION 3.21.0)

project(hw-counters LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(HW_COUNTERS_ENABLE_KPC "Enable macOS Apple Silicon KPC backend" ${APPLE})
option(HW_COUNTERS_ENABLE_PAPI "Enable Linux PAPI backend" OFF)
option(HW_COUNTERS_BUILD_TESTS "Build hw-counters tests" ${PROJECT_IS_TOP_LEVEL})

if(HW_COUNTERS_ENABLE_KPC AND APPLE AND HW_COUNTERS_ENABLE_PAPI)
    message(FATAL_ERROR
        "hw-counters: HW_COUNTERS_ENABLE_KPC and HW_COUNTERS_ENABLE_PAPI are mutually exclusive; enable at most one")
endif()

add_library(hw_counters STATIC
    src/counter_backend.cpp
)
add_library(hw_counters::hw_counters ALIAS hw_counters)
target_compile_features(hw_counters PUBLIC cxx_std_17)
set_target_properties(hw_counters PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(hw_counters
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_options(hw_counters PRIVATE -Wall -Wextra)

if(HW_COUNTERS_ENABLE_KPC AND APPLE)
    target_compile_definitions(hw_counters PRIVATE HW_COUNTERS_HAS_KPC)
endif()

if(HW_COUNTERS_ENABLE_PAPI)
    find_library(PAPI_LIBRARY NAMES papi REQUIRED)
    find_path(PAPI_INCLUDE_DIR NAMES papi.h REQUIRED)
    target_compile_definitions(hw_counters PRIVATE HW_COUNTERS_HAS_PAPI)
    target_include_directories(hw_counters PRIVATE ${PAPI_INCLUDE_DIR})
    target_link_libraries(hw_counters PRIVATE ${PAPI_LIBRARY})
endif()

if(HW_COUNTERS_BUILD_TESTS)
    include(CTest)
    add_executable(hw-counters-selftest tests/selftest.cpp)
    target_include_directories(hw-counters-selftest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(hw-counters-selftest PRIVATE hw_counters::hw_counters)
    target_compile_options(hw-counters-selftest PRIVATE -Wall -Wextra)
    add_test(NAME hw-counters-selftest COMMAND hw-counters-selftest)

    if(HW_COUNTERS_ENABLE_KPC AND APPLE)
        add_executable(hw-counters-kpc-test tests/kpc_privileged_test.cpp)
        target_link_libraries(hw-counters-kpc-test PRIVATE hw_counters::hw_counters)
        target_compile_options(hw-counters-kpc-test PRIVATE -Wall -Wextra)
        add_test(NAME hw-counters-kpc-test COMMAND hw-counters-kpc-test)
        set_tests_properties(hw-counters-kpc-test PROPERTIES LABELS "privileged")
    endif()
endif()
