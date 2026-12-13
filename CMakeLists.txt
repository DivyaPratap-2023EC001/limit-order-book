cmake_minimum_required(VERSION 3.16)
project(limit_order_book LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(LOB_SANITIZE "Build with AddressSanitizer + UBSan" OFF)
if(LOB_SANITIZE AND NOT MSVC)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(lob src/order_book.cpp
    src/event_log.cpp
    src/matching_engine.cpp)
target_include_directories(lob PUBLIC include)
target_compile_options(lob PRIVATE -Wall -Wextra -Wpedantic)

include(FetchContent)
FetchContent_Declare(googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.tar.gz)
FetchContent_MakeAvailable(googletest)

enable_testing()
add_executable(order_book_tests tests/order_book_test.cpp
    tests/event_log_test.cpp
    tests/engine_test.cpp)
target_link_libraries(order_book_tests PRIVATE lob gtest_main)
target_compile_options(order_book_tests PRIVATE -Wall -Wextra)
include(GoogleTest)
gtest_discover_tests(order_book_tests)

option(LOB_BUILD_BENCHMARKS "Build Google Benchmark targets" ON)
if(LOB_BUILD_BENCHMARKS)
    include(FetchContent)
    set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
    set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googlebenchmark
        URL https://github.com/google/benchmark/archive/refs/tags/v1.9.4.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(googlebenchmark)

    add_executable(order_book_bench benchmarks/order_book_bench.cpp)
    target_link_libraries(order_book_bench PRIVATE lob benchmark::benchmark_main)
    target_compile_options(order_book_bench PRIVATE -Wall -Wextra -Wpedantic)

    add_executable(engine_bench benchmarks/engine_bench.cpp)
    target_link_libraries(engine_bench PRIVATE lob benchmark::benchmark_main)
    target_compile_options(engine_bench PRIVATE -Wall -Wextra -Wpedantic)
endif()

find_package(Threads REQUIRED)
target_link_libraries(lob PUBLIC Threads::Threads)

option(LOB_TSAN "Enable ThreadSanitizer" OFF)
if(LOB_TSAN)
    if(LOB_SANITIZE)
        message(FATAL_ERROR "LOB_SANITIZE (ASan/UBSan) and LOB_TSAN (TSan) cannot be enabled together")
    endif()
    target_compile_options(lob PUBLIC -fsanitize=thread -fno-omit-frame-pointer)
    target_link_options(lob PUBLIC -fsanitize=thread)
endif()

option(LOB_BUILD_SERVER "Build Crow REST + WebSocket server" ON)
if(LOB_BUILD_SERVER)
    include(FetchContent)

    FetchContent_Declare(
        asio
        URL https://github.com/chriskohlhoff/asio/archive/refs/tags/asio-1-30-2.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(asio)

    set(ASIO_INCLUDE_DIR "${asio_SOURCE_DIR}/asio/include" CACHE PATH "" FORCE)
    set(CROW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CROW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(CROW_USE_BOOST OFF CACHE BOOL "" FORCE)
    set(CROW_AMALGAMATE OFF CACHE BOOL "" FORCE)
    set(CROW_ENABLE_COMPRESSION OFF CACHE BOOL "" FORCE)

    FetchContent_Declare(
        crow
        URL https://github.com/CrowCpp/Crow/archive/refs/tags/v1.2.0.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(crow)

    add_executable(lob_server src/server_main.cpp)
    target_link_libraries(lob_server PRIVATE lob Crow::Crow)
    target_compile_definitions(lob_server PRIVATE ASIO_STANDALONE)
    target_include_directories(lob_server SYSTEM PRIVATE "${asio_SOURCE_DIR}/asio/include")
    target_compile_options(lob_server PRIVATE -Wall -Wextra -Wpedantic)
endif()
