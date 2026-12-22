cmake_minimum_required(VERSION 3.16)

project(buffer-bridge
    VERSION 1.0.0
    DESCRIPTION "Enterprise-grade multithreaded POSIX producer-consumer engine and benchmarking suite"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUFFER_BRIDGE_BUILD_TESTS "Build unit and concurrency stress tests" ON)
option(BUFFER_BRIDGE_ENABLE_TSAN "Enable ThreadSanitizer (-fsanitize=thread)" OFF)
option(BUFFER_BRIDGE_ENABLE_ASAN "Enable AddressSanitizer + UBSan" OFF)
option(BUFFER_BRIDGE_WERROR "Treat compiler warnings as errors (-Werror)" OFF)

if(BUFFER_BRIDGE_ENABLE_TSAN AND BUFFER_BRIDGE_ENABLE_ASAN)
    message(FATAL_ERROR "Cannot enable both ThreadSanitizer and AddressSanitizer simultaneously.")
endif()

find_package(Threads REQUIRED)

set(BUFFER_BRIDGE_WARNINGS -Wall -Wextra -Wpedantic)
if(BUFFER_BRIDGE_WERROR)
    list(APPEND BUFFER_BRIDGE_WARNINGS -Werror)
endif()

set(BUFFER_BRIDGE_SANITIZERS "")
if(BUFFER_BRIDGE_ENABLE_TSAN)
    set(BUFFER_BRIDGE_SANITIZERS -fsanitize=thread -fno-omit-frame-pointer -g -O1)
elseif(BUFFER_BRIDGE_ENABLE_ASAN)
    set(BUFFER_BRIDGE_SANITIZERS -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1)
endif()

add_library(buffer_bridge_core STATIC
    src/logger.cpp
    src/metrics.cpp
    src/cli_parser.cpp
    src/thread_pool.cpp
)

target_include_directories(buffer_bridge_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(buffer_bridge_core
    PUBLIC
        ${BUFFER_BRIDGE_WARNINGS}
        ${BUFFER_BRIDGE_SANITIZERS}
)

target_link_options(buffer_bridge_core
    PUBLIC
        ${BUFFER_BRIDGE_SANITIZERS}
)

target_link_libraries(buffer_bridge_core
    PUBLIC
        Threads::Threads
)

add_executable(buffer-bridge src/main.cpp)
target_link_libraries(buffer-bridge PRIVATE buffer_bridge_core)

add_custom_target(run
    COMMAND $<TARGET_FILE:buffer-bridge> --producers 4 --consumers 4 --capacity 16 --items 10000
    DEPENDS buffer-bridge
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running buffer-bridge demo (4P x 4C, capacity=16, items=10000)"
)

add_custom_target(benchmark
    COMMAND $<TARGET_FILE:buffer-bridge> --benchmark --items 50000
    DEPENDS buffer-bridge
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running buffer-bridge benchmark matrix"
)

if(BUFFER_BRIDGE_BUILD_TESTS)
    enable_testing()

    add_executable(test_bounded_buffer tests/test_bounded_buffer.cpp)
    target_link_libraries(test_bounded_buffer PRIVATE buffer_bridge_core)
    add_test(NAME bounded_buffer_unit_tests COMMAND test_bounded_buffer)

    add_executable(test_stress tests/test_stress.cpp)
    target_link_libraries(test_stress PRIVATE buffer_bridge_core)
    add_test(NAME concurrency_stress_tests COMMAND test_stress)
endif()
