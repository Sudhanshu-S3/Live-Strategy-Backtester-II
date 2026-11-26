# Command-line tools that talk to the network (not run by ctest).
add_executable(live_book_verify live_book_verify.cpp)
target_link_libraries(live_book_verify PRIVATE hft_system_core)
