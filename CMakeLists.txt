cmake_minimum_required(VERSION 3.20)
project(MazeGame VERSION 3.0.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(MAZE_ENABLE_ASAN_UBSAN "Enable AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
option(MAZE_ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(MAZE_ENABLE_FUZZ "Build libFuzzer protocol harness (requires Clang)" OFF)

# ── Compiler flags ──────────────────────────────────────────────────────────
if(MSVC)
    add_compile_options($<$<CONFIG:Release>:/O2> $<$<CONFIG:Release>:/DNDEBUG>)
else()
    add_compile_options($<$<CONFIG:Release>:-O3> $<$<CONFIG:Release>:-DNDEBUG>)
    if(NOT MAZE_ENABLE_ASAN_UBSAN AND NOT MAZE_ENABLE_TSAN AND NOT MAZE_ENABLE_FUZZ)
        add_link_options($<$<CONFIG:Release>:-flto>)
    endif()
    if(MAZE_ENABLE_ASAN_UBSAN)
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
        add_link_options(-fsanitize=address,undefined)
    elseif(MAZE_ENABLE_TSAN)
        add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g)
        add_link_options(-fsanitize=thread)
    endif()
endif()

# ── FetchContent dependencies ──────────────────────────────────────────────
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)
include(FetchContent)

if(WIN32)
    set(CMAKE_REQUIRED_LIBRARIES ws2_32)
endif()
FetchContent_Declare(enet
    GIT_REPOSITORY https://github.com/lsalzman/enet.git
    GIT_TAG        v1.3.17
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(enet)
target_include_directories(enet PUBLIC ${enet_SOURCE_DIR}/include)

FetchContent_Declare(ftxui
    GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
    GIT_TAG        v5.0.0
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(ftxui)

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
        target_compile_options(${target} PRIVATE /W4 /permissive- /wd4324)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# ── Core header-only library ───────────────────────────────────────────────
add_library(maze_core INTERFACE)
target_include_directories(maze_core INTERFACE ${CMAKE_SOURCE_DIR}/src)
if(WIN32)
    target_compile_definitions(maze_core INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

# ── Pure deterministic simulation library (zero ENet / zero threads) ───────
add_library(maze_sim STATIC
    src/server/maze_generator.cpp
    src/server/game_sim.cpp
)
target_link_libraries(maze_sim PUBLIC maze_core)
maze_set_warnings(maze_sim)

# ── Network library (single-owner ENet + slab allocator) ───────────────────
add_library(maze_net STATIC
    src/net/enet_alloc.cpp
    src/net/net_server.cpp
    src/net/net_client.cpp
)
target_link_libraries(maze_net PUBLIC maze_core enet)
if(WIN32)
    target_link_libraries(maze_net PUBLIC ws2_32 winmm)
endif()
maze_set_warnings(maze_net)

# ── Server executable ──────────────────────────────────────────────────────
add_executable(maze_server
    src/server/server_main.cpp
    src/server/game_server.cpp
)
target_link_libraries(maze_server PRIVATE maze_sim maze_net)
maze_set_warnings(maze_server)

# ── Client executable ──────────────────────────────────────────────────────
add_executable(maze_client
    src/client/client_main.cpp
    src/client/game_client.cpp
)
target_link_libraries(maze_client PRIVATE
    maze_net
    ftxui::screen
    ftxui::dom
    ftxui::component
)
maze_set_warnings(maze_client)

# ── Deterministic replay verifier ──────────────────────────────────────────
add_executable(maze_replay src/tools/replay_tool.cpp)
target_link_libraries(maze_replay PRIVATE maze_sim)
maze_set_warnings(maze_replay)

# ── Benchmarks & load generator ────────────────────────────────────────────
add_executable(latency_bench bench/latency_bench.cpp)
target_link_libraries(latency_bench PRIVATE maze_core)
maze_set_warnings(latency_bench)

add_executable(load_gen bench/load_gen.cpp)
target_link_libraries(load_gen PRIVATE maze_net)
maze_set_warnings(load_gen)

# ── Optional libFuzzer harness ─────────────────────────────────────────────
if(MAZE_ENABLE_FUZZ)
    add_executable(fuzz_protocol fuzz/fuzz_protocol.cpp)
    target_link_libraries(fuzz_protocol PRIVATE maze_sim)
    target_compile_options(fuzz_protocol PRIVATE -fsanitize=fuzzer,address,undefined -g)
    target_link_options(fuzz_protocol PRIVATE -fsanitize=fuzzer,address,undefined)
endif()

# ── Unit + Integration Tests ───────────────────────────────────────────────
enable_testing()

add_executable(maze_tests
    tests/test_spsc_queue.cpp
    tests/test_mpsc_queue.cpp
    tests/test_seqlock.cpp
    tests/test_protocol.cpp
    tests/test_core_primitives.cpp
    tests/test_game_sim.cpp
    tests/test_integration_udp.cpp
    src/server/game_server.cpp
)
target_link_libraries(maze_tests PRIVATE maze_sim maze_net GTest::gtest_main)
maze_set_warnings(maze_tests)

include(GoogleTest)
gtest_discover_tests(maze_tests)

# ── CPack release packaging ────────────────────────────────────────────────
set(CPACK_PACKAGE_NAME "MazeGame")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Hardened Low-Latency Lock-Free Multiplayer Terminal Maze Game")
set(CPACK_RESOURCE_FILE_README "${CMAKE_SOURCE_DIR}/README.md")

if(WIN32)
    set(CPACK_GENERATOR "ZIP")
else()
    set(CPACK_GENERATOR "TGZ")
endif()

install(TARGETS maze_server maze_client maze_replay load_gen RUNTIME DESTINATION bin)
install(FILES README.md LICENSE DESTINATION .)

include(CPack)
