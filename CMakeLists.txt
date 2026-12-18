cmake_minimum_required(VERSION 3.16)
project(mini_exchange CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

# The matching engine itself, as a library every other target links to.
add_library(exchange src/order_book.cpp src/fast_order_book.cpp src/engine.cpp src/net.cpp)
target_include_directories(exchange PUBLIC include)

# Type orders by hand and watch them match.
add_executable(exchange_cli apps/cli.cpp)
target_link_libraries(exchange_cli PRIVATE exchange)

# Unit tests + randomized test against a slow reference implementation.
add_executable(tests tests/test_order_book.cpp)
target_link_libraries(tests PRIVATE exchange)

# Throughput and latency percentiles.
add_executable(bench bench/bench_order_book.cpp)
target_link_libraries(bench PRIVATE exchange)

enable_testing()
add_test(NAME order_book_tests COMMAND tests)

# Wire protocol: sizes, round trips, framing.
add_executable(test_protocol tests/test_protocol.cpp)
target_link_libraries(test_protocol PRIVATE exchange)
add_test(NAME protocol_tests COMMAND test_protocol)

# Engine: replies, market data, and a feed-only receiver rebuilding the exact book.
add_executable(test_engine tests/test_engine.cpp)
target_link_libraries(test_engine PRIVATE exchange)
add_test(NAME engine_tests COMMAND test_engine)

# Networked exchange (Linux: epoll), a trading client, and an order flow generator.
add_executable(exchange_server apps/exchange_server.cpp)
target_link_libraries(exchange_server PRIVATE exchange)
add_executable(trader apps/trader.cpp)
target_link_libraries(trader PRIVATE exchange)
add_executable(flow_gen apps/flow_gen.cpp)
target_link_libraries(flow_gen PRIVATE exchange)
add_test(NAME end_to_end COMMAND ${CMAKE_SOURCE_DIR}/tests/integration.sh ${CMAKE_BINARY_DIR})
