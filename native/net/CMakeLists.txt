# ABOUTME: wotlane netcode with no game code: the wotm_net library (protocol, lockstep, client), the wotm_server server and tests.
# ABOUTME: Builds standalone (tools\build_net.bat) or inside the runtime (add_subdirectory in PS2Recomp's CMake, for wotm.exe).
cmake_minimum_required(VERSION 3.24)
project(wotm_net C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(
    enet
    GIT_REPOSITORY "https://github.com/lsalzman/enet.git"
    GIT_TAG "v1.3.18"
)
FetchContent_MakeAvailable(enet)
if(WIN32)
    target_link_libraries(enet PUBLIC ws2_32 winmm)
endif()

find_package(Threads REQUIRED)   # the client runs on a thread; on Linux g++ needs -pthread

# zstd, vendored (native/third_party/zstd/README.md): the thin spectators' stream is compressed with it. Plain C on every target (no
# assembly), single-threaded
set(WOTM_ZSTD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/zstd/lib")
file(GLOB WOTM_ZSTD_SOURCES "${WOTM_ZSTD_DIR}/common/*.c" "${WOTM_ZSTD_DIR}/compress/*.c" "${WOTM_ZSTD_DIR}/decompress/*.c")
add_library(wotm_zstd STATIC ${WOTM_ZSTD_SOURCES})
target_include_directories(wotm_zstd PUBLIC "${WOTM_ZSTD_DIR}")
target_compile_definitions(wotm_zstd PRIVATE ZSTD_DISABLE_ASM)

# the match transports: ENet (native), WebSocket over TCP (native, tests) and the page's WebSocket (browser build only)
add_library(wotm_net STATIC wotm_child_process.cpp wotm_lobby_client.cpp wotm_net_client.cpp wotm_net_master.cpp wotm_net_server.cpp wotm_net_transport_enet.cpp
    wotm_net_transport_ws.cpp wotm_net_transport_web.cpp)
target_include_directories(wotm_net PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${enet_SOURCE_DIR}/include")
target_link_libraries(wotm_net PUBLIC enet wotm_zstd Threads::Threads)
if(WIN32)
    target_compile_definitions(wotm_net PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

add_executable(wotm_net_test wotm_net_test.cpp)
target_link_libraries(wotm_net_test PRIVATE wotm_net)

add_executable(wotm_server wotm_server.cpp)
target_link_libraries(wotm_server PRIVATE wotm_net)

add_executable(wotm_net_probe wotm_net_probe.cpp)
target_link_libraries(wotm_net_probe PRIVATE wotm_net)

# times the drop-in state's packing on saved states (WOTM_NET_SAVESTATE): pack, and unpack in MatchClient's steps
add_executable(wotm_statezip_bench wotm_statezip_bench.cpp)
target_link_libraries(wotm_statezip_bench PRIVATE wotm_net)

add_executable(wotm_net_load wotm_net_load.cpp)
target_link_libraries(wotm_net_load PRIVATE wotm_net)

add_executable(wotm_lobby wotm_lobby.cpp)
target_link_libraries(wotm_lobby PRIVATE wotm_net)
