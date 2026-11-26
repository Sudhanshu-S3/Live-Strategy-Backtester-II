# Benchmarks (not run by ctest). Build them in a tree configured with -DHFT_INSTRUMENTATION=OFF;
# see BENCHMARKS.md.
add_executable(eventbus_bench eventbus_bench.cpp)
target_link_libraries(eventbus_bench PRIVATE hft_system_core)

add_executable(alloc_per_dispatch alloc_per_dispatch.cpp)
target_link_libraries(alloc_per_dispatch PRIVATE hft_system_core)

add_executable(parser_bench parser_bench.cpp)
target_link_libraries(parser_bench PRIVATE hft_system_core)
