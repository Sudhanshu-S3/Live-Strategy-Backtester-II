add_library(hft_system_core
    core/EventBus.cpp
    core/Log.cpp
    core/PortfolioManager.cpp
    core/Application.cpp
    config/ConfigParser.cpp
    data/HistoricCSVDataHandler.cpp
    data/WebSocketDataHandler.cpp
    market/DepthParser.cpp
    market/DepthSync.cpp
    market/DepthCapture.cpp
    market/LocalOrderBook.cpp
    market/BinanceRest.cpp
    strategy/Strategy.cpp
    strategy/BuyEveryTickStrategy.cpp
    strategy/OrderBookImbalanceStrategy.cpp
    strategy/StrategyManager.cpp
    risk/RiskManager.cpp
    execution/ExecutionHandler.cpp
    analytics/Analytics.cpp
    analytics/MarketRegimeDetector.cpp
    analytics/MonteCarloSimulator.cpp
    analytics/Optimizer.cpp
    analytics/WalkForwardAnalyzer.cpp
    analytics/MLModelManager.cpp
    api/APIServer.cpp
    utils/TimerGuard.cpp
)

target_include_directories(hft_system_core PUBLIC
    "${PROJECT_SOURCE_DIR}/include"
)

target_link_libraries(hft_system_core PUBLIC
    spdlog::spdlog
    simdjson::simdjson
    Boost::system
    Boost::thread
    OpenSSL::SSL
    OpenSSL::Crypto
    cpr::cpr
)

if(HFT_INSTRUMENTATION)
    target_compile_definitions(hft_system_core PUBLIC HFT_ENABLE_INSTRUMENTATION=1)
else()
    target_compile_definitions(hft_system_core PUBLIC HFT_ENABLE_INSTRUMENTATION=0)
endif()
