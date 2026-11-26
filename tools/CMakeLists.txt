# Command-line tools that talk to the network (not run by ctest).
add_executable(live_book_verify live_book_verify.cpp)
target_link_libraries(live_book_verify PRIVATE hft_system_core)

# Offline replay of a capture written by live_book_verify (no network).
add_executable(replay_capture replay_capture.cpp)
target_link_libraries(replay_capture PRIVATE hft_system_core)
