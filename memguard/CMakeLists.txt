cmake_minimum_required(VERSION 3.16)
project(memguard VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ─── Library ──────────────────────────────────────────────────────────────────
add_library(memguard
    src/MemoryPool.cpp
    src/PressureHandler.cpp
    src/MemGuard.cpp
    $<$<PLATFORM_ID:Darwin>:src/platform/Darwin.cpp>
    $<$<PLATFORM_ID:Linux>:src/platform/Linux.cpp>
    $<$<PLATFORM_ID:Windows>:src/platform/Windows.cpp>
)

if(EMSCRIPTEN)
    target_sources(memguard PRIVATE src/platform/Emscripten.cpp)
endif()

target_include_directories(memguard PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_options(memguard PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
)

if(UNIX AND NOT APPLE)
    target_link_libraries(memguard PRIVATE pthread)
endif()

# ─── Tests ────────────────────────────────────────────────────────────────────
option(MEMGUARD_BUILD_TESTS "Build memguard tests" ON)

if(MEMGUARD_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
