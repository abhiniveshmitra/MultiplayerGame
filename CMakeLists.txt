cmake_minimum_required(VERSION 3.20)
project(MazeGame VERSION 1.0.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ── Compiler flags ──────────────────────────────────────────────────────────
# Only apply optimization flags globally (safe for all targets).
# Warning flags are applied per-target to avoid breaking FetchContent deps.
if(MSVC)
    add_compile_options($<$<CONFIG:Release>:/O2> $<$<CONFIG:Release>:/DNDEBUG>)
else()
    add_compile_options($<$<CONFIG:Release>:-O3> $<$<CONFIG:Release>:-DNDEBUG>)
    add_link_options($<$<CONFIG:Release>:-flto>)
    add_compile_options($<$<CONFIG:Debug>:-fsanitize=address,undefined> $<$<CONFIG:Debug>:-fno-omit-frame-pointer>)
    add_link_options($<$<CONFIG:Debug>:-fsanitize=address,undefined>)
endif()

# ── FetchContent dependencies ──────────────────────────────────────────────
# Workaround: ENet's CMakeLists.txt uses cmake_minimum_required with a version
# below 3.5, which modern CMake rejects. This policy override fixes it.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)

include(FetchContent)

# ENet — reliable UDP library
# Note: v1.3.18 has a broken CMakeLists.txt, so we use v1.3.17
if(WIN32)
    # ENet's CMake checks need ws2_32 to detect socket functions on Windows
    set(CMAKE_REQUIRED_LIBRARIES ws2_32)
endif()
FetchContent_Declare(enet
    GIT_REPOSITORY https://github.com/lsalzman/enet.git
    GIT_TAG        v1.3.17
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(enet)

# ENet v1.3.17 doesn't export include dirs on its target — add manually
target_include_directories(enet PUBLIC ${enet_SOURCE_DIR}/include)

# FTXUI — terminal UI library
FetchContent_Declare(ftxui
    GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
    GIT_TAG        v5.0.0
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(ftxui)

# Google Test for unit tests
FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.14.0
    GIT_SHALLOW    TRUE
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# ── Helper: apply strict warning flags to our own targets only ─────────────
function(maze_set_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive-)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# ── Core library (header-only lock-free structures) ────────────────────────
add_library(maze_core INTERFACE)
target_include_directories(maze_core INTERFACE ${CMAKE_SOURCE_DIR}/src)
if(WIN32)
    # Prevent windows.h (pulled in by enet/win32.h & console.h) from defining
    # min/max macros that break std::min/std::max on MSVC, and exclude winsock.h.
    target_compile_definitions(maze_core INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# ── Protocol library ──────────────────────────────────────────────────────
# We use a lightweight hand-rolled binary protocol (no FlatBuffers codegen needed)
# The protocol headers are in src/core/protocol.h

# ── Server ─────────────────────────────────────────────────────────────────
add_executable(maze_server
    src/server/server_main.cpp
    src/server/game_server.cpp
    src/server/maze_generator.cpp
    src/net/net_server.cpp
)
target_link_libraries(maze_server PRIVATE maze_core enet)
if(WIN32)
    target_link_libraries(maze_server PRIVATE ws2_32 winmm)
endif()
target_compile_definitions(maze_server PRIVATE _CRT_SECURE_NO_WARNINGS)
maze_set_warnings(maze_server)

# ── Client ─────────────────────────────────────────────────────────────────
add_executable(maze_client
    src/client/client_main.cpp
    src/client/game_client.cpp
    src/net/net_client.cpp
)
target_link_libraries(maze_client PRIVATE
    maze_core
    enet
    ftxui::screen
    ftxui::dom
    ftxui::component
)
if(WIN32)
    target_link_libraries(maze_client PRIVATE ws2_32 winmm)
endif()
target_compile_definitions(maze_client PRIVATE _CRT_SECURE_NO_WARNINGS)
maze_set_warnings(maze_client)

# ── Tests ──────────────────────────────────────────────────────────────────
enable_testing()

add_executable(maze_tests
    tests/test_spsc_queue.cpp
    tests/test_mpsc_queue.cpp
    tests/test_seqlock.cpp
    tests/test_protocol.cpp
    tests/test_core_primitives.cpp
)
target_link_libraries(maze_tests PRIVATE maze_core GTest::gtest_main)
target_include_directories(maze_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
maze_set_warnings(maze_tests)

include(GoogleTest)
gtest_discover_tests(maze_tests)

# ── Latency Benchmark ─────────────────────────────────────────────────────
add_executable(latency_bench bench/latency_bench.cpp)
target_link_libraries(latency_bench PRIVATE maze_core)
target_include_directories(latency_bench PRIVATE ${CMAKE_SOURCE_DIR}/src)
maze_set_warnings(latency_bench)

# ── CPack for downloadable release ─────────────────────────────────────────
set(CPACK_PACKAGE_NAME "MazeGame")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "HFT-Grade Low-Latency Multiplayer Terminal Maze Game")
set(CPACK_RESOURCE_FILE_README "${CMAKE_SOURCE_DIR}/README.md")

if(WIN32)
    set(CPACK_GENERATOR "ZIP")
else()
    set(CPACK_GENERATOR "TGZ")
endif()

install(TARGETS maze_server maze_client RUNTIME DESTINATION bin)
install(FILES README.md DESTINATION .)

include(CPack)

