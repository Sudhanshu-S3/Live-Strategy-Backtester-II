# tests/CMakeLists.txt

add_executable(run_tests
    main_test.cpp
    portfolio_manager_test.cpp
    strategy_manager_test.cpp
    execution_handler_test.cpp
    integration_test.cpp
    depth_parser_test.cpp
    csv_ohlc_signal_test.cpp
    event_bus_test.cpp
    csv_missing_file_test.cpp
    order_book_test.cpp
    performance_monitor_test.cpp
    backtest_golden_test.cpp
    portfolio_accounting_test.cpp
    event_bus_stress_test.cpp
    recorded_depth_test.cpp
)

target_include_directories(run_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
)

target_link_libraries(run_tests PRIVATE
    hft_system_core
    GTest::gtest_main
    GTest::gmock
    OpenSSL::SSL
    OpenSSL::Crypto
)

include(GoogleTest)
gtest_discover_tests(run_tests)