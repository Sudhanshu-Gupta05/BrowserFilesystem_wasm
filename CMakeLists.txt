cmake_minimum_required(VERSION 3.20)
project(wasm_filesystem VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ----------------------------------------------------------------
# Source files
# ----------------------------------------------------------------
set(WFS_CPP_SOURCES
    src/cpp/filesystem/FileSystem.cpp
    src/cpp/process/ProcessTable.cpp
)

set(WFS_BINDING_SOURCES
    src/cpp/bindings/bindings.cpp
    src/cpp/bindings/process_bindings.cpp
)

set(WFS_HEADERS
    src/cpp/filesystem/ErrorCode.hpp
    src/cpp/filesystem/FileEntry.hpp
    src/cpp/filesystem/MemoryPool.hpp
    src/cpp/filesystem/FileSystem.hpp
    src/cpp/process/Signal.hpp
    src/cpp/process/ProcessTable.hpp
)

# ----------------------------------------------------------------
# Platform detection
# ----------------------------------------------------------------
if(EMSCRIPTEN)
    message(STATUS "wasm_filesystem: building for WebAssembly (Emscripten)")
else()
    message(STATUS "wasm_filesystem: building native (tests/tooling only)")
endif()

# ----------------------------------------------------------------
# memguard — memory-pressure manager (vendored)
# ----------------------------------------------------------------
set(MEMGUARD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(memguard)

# ----------------------------------------------------------------
# Shared compiler options
# ----------------------------------------------------------------
add_library(wfs_options INTERFACE)
target_include_directories(wfs_options INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cpp
)
target_compile_options(wfs_options INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wno-unused-parameter
    $<$<CONFIG:Debug>:   -O0 -g>
    $<$<CONFIG:Release>: -O3 -DNDEBUG>
    $<$<CONFIG:RelWithDebInfo>: -O2 -g -DNDEBUG>
)

if(EMSCRIPTEN)
    target_compile_options(wfs_options INTERFACE
        -pthread
        -fwasm-exceptions
        -s USE_PTHREADS=1
        $<$<CONFIG:Release>: -Oz -flto -finline-functions>
        $<$<CONFIG:Debug>:   -O1 -g -gsplit-dwarf>
    )
endif()

# ----------------------------------------------------------------
# Core static library (no Emscripten dependency — testable natively)
# ----------------------------------------------------------------
add_library(wfs_core STATIC ${WFS_CPP_SOURCES} ${WFS_HEADERS})
target_link_libraries(wfs_core PUBLIC wfs_options memguard)

# ----------------------------------------------------------------
# WASM target (only built with Emscripten)
# ----------------------------------------------------------------
if(EMSCRIPTEN)
    add_executable(wasm_filesystem ${WFS_BINDING_SOURCES})
    target_link_libraries(wasm_filesystem PRIVATE wfs_core wfs_options)

    # ---- Emscripten link flags ----
    set(EMCC_FLAGS "")

    # Module format — matches psweb pattern
    list(APPEND EMCC_FLAGS
        "-s MODULARIZE=1"
        "-s EXPORT_NAME='WasmFilesystem'"
        "-s ENVIRONMENT=web,worker"
    )

    # Two-thread system:
    #   Thread 1 (WASM main): C++ filesystem runs proxied to a pthread
    #   Thread 2 (JS worker): filesystem.worker.ts batches async operations
    list(APPEND EMCC_FLAGS
        "-pthread"
        "-s USE_PTHREADS=1"
        "-s PROXY_TO_PTHREAD=1"
        "-s PTHREAD_POOL_SIZE=4"     # main proxy + fs worker + 2 spare for process workers
        "-s ALLOW_MEMORY_GROWTH=1"
        "-s INITIAL_MEMORY=33554432" # 32 MB  — enough for typical file workloads
        "-s MAXIMUM_MEMORY=268435456" # 256 MB — capped for safety
        "-s ABORTING_MALLOC=0"        # Return nullptr instead of abort on OOM
        "-s ALLOW_TABLE_GROWTH=1"
        "-s WASM_BIGINT=1"
    )

    # Exception handling — use Wasm exceptions for smaller code size
    list(APPEND EMCC_FLAGS
        "-fwasm-exceptions"
        "-s SUPPORT_LONGJMP=wasm"
    )

    # embind (required for EMSCRIPTEN_BINDINGS)
    list(APPEND EMCC_FLAGS
        "--bind"
    )

    # JS symbols exported from C++
    list(APPEND EMCC_FLAGS
        "-s EXPORTED_FUNCTIONS=['_malloc','_free','_main']"
        "-s EXPORTED_RUNTIME_METHODS=['ccall','cwrap','UTF8ToString','stringToNewUTF8']"
    )

    # Release-only: strip debug info, optimize output size
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        list(APPEND EMCC_FLAGS
            "-Oz"
            "--closure 1"
            "-flto"
        )
    endif()

    # Debug: source maps
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        list(APPEND EMCC_FLAGS
            "-g"
            "-s ASSERTIONS=2"
            "-s SAFE_HEAP=1"
            "-s STACK_OVERFLOW_CHECK=2"
        )
    endif()

    # Apply link flags
    string(REPLACE ";" " " EMCC_FLAGS_STR "${EMCC_FLAGS}")
    set_target_properties(wasm_filesystem PROPERTIES
        LINK_FLAGS "${EMCC_FLAGS_STR}"
        SUFFIX ".js"                    # Emscripten generates .js + .wasm pair
    )

    # Output files: wasm_filesystem.js, wasm_filesystem.wasm
    set_target_properties(wasm_filesystem PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/dist
    )

    message(STATUS "  WASM output: ${CMAKE_BINARY_DIR}/dist/wasm_filesystem.{js,wasm}")
endif()

# ----------------------------------------------------------------
# Native unit tests (runs without Emscripten)
# ----------------------------------------------------------------
if(NOT EMSCRIPTEN AND BUILD_TESTS)
    enable_testing()

    # Homebrew on Apple Silicon puts cmake configs here
    list(APPEND CMAKE_PREFIX_PATH /opt/homebrew)
    find_package(GTest REQUIRED)

    add_executable(wfs_tests
        tests/test_filesystem.cpp
        tests/test_memory_pool.cpp
        tests/test_process_table.cpp
    )
    target_link_libraries(wfs_tests PRIVATE wfs_core wfs_options GTest::gtest_main)
    include(GoogleTest)
    gtest_discover_tests(wfs_tests)
    message(STATUS "Tests enabled — ${CMAKE_BINARY_DIR}/wfs_tests")
endif()
