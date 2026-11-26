
# Project Definition & C++ Standard

cmake_minimum_required(VERSION 3.20)
project(HFT_System LANGUAGES CXX)

add_compile_definitions(PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -DNDEBUG")

# Timing instrumentation (TIME_FUNCTION, EventBus per-dispatch metrics). Benchmarks build with it OFF
# so that they measure the code, not the measuring code.
option(HFT_INSTRUMENTATION "Compile PerformanceMonitor instrumentation into the hot paths" ON)

# Optional sanitizer for every target, dependencies included (e.g. -DHFT_SANITIZER=thread for TSan,
# or address,undefined). Set before the dependencies are added so they are instrumented too.
set(HFT_SANITIZER "" CACHE STRING "Sanitizer(s) passed to -fsanitize= (empty = none)")
if(HFT_SANITIZER)
    add_compile_options(-fsanitize=${HFT_SANITIZER} -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${HFT_SANITIZER})
endif()
set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "-O3 -march=native -g -DNDEBUG")

# --- Set Output Directories ---
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# --- Find System Dependencies ---
# Use the BoostConfig.cmake that Boost installs (CMake 3.30+ removed the old FindBoost module).
if(POLICY CMP0167)
    cmake_policy(SET CMP0167 NEW)
endif()
# Beast is header-only and ships inside Boost, so we use the Beast that matches the installed
# Boost.Asio. A separately pinned Beast (boost-1.74.0) does not compile against a newer Asio.
find_package(Boost 1.74 REQUIRED COMPONENTS system thread)
find_package(OpenSSL REQUIRED)


# Dependency Management (FetchContent)

include(FetchContent)

FetchContent_Declare(spdlog GIT_REPOSITORY https://github.com/gabime/spdlog.git GIT_TAG v1.14.1)
FetchContent_MakeAvailable(spdlog)

FetchContent_Declare(googletest GIT_REPOSITORY https://github.com/google/googletest.git GIT_TAG v1.14.0)
FetchContent_MakeAvailable(googletest)

FetchContent_Declare(simdjson GIT_REPOSITORY https://github.com/simdjson/simdjson.git GIT_TAG v3.9.5)
FetchContent_MakeAvailable(simdjson)

FetchContent_Declare(
    cpr
    GIT_REPOSITORY https://github.com/libcpr/cpr.git
    GIT_TAG        1.10.5
)
FetchContent_MakeAvailable(cpr)



# Project Structure & Main Executable

add_subdirectory(src)
enable_testing()
add_subdirectory(tests)
add_subdirectory(tools)
add_subdirectory(bench)

add_executable(hft_system main.cpp)

target_link_libraries(hft_system PRIVATE
    hft_system_core
    OpenSSL::SSL
    OpenSSL::Crypto
)