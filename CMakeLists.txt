# ==============================================================================
# BattleServer 顶层构建脚本 (CMakeLists.txt)
#
# 目标划分：
#   - battle_proto   : Protobuf 自动生成的协议 C++ 代码
#   - bs_core        : 公共基础库（common + protocol + battle 纯战斗逻辑）
#   - bs_server_lib  : 服务端网络与调度库（network + room + server 路由）
#   - battle_server  : 服务端可执行程序
#   - bs_tests       : 单元测试与集成测试
# ==============================================================================

cmake_minimum_required(VERSION 3.20)
project(BattleServer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---------- 1. 查找第三方依赖库 ----------
find_package(asio CONFIG QUIET)
if(NOT TARGET asio::asio)
    find_path(ASIO_INCLUDE_DIR asio.hpp REQUIRED)
    add_library(asio::asio INTERFACE IMPORTED)
    target_include_directories(asio::asio INTERFACE ${ASIO_INCLUDE_DIR})
endif()

find_package(Protobuf CONFIG QUIET)
if(NOT Protobuf_FOUND)
    find_package(Protobuf REQUIRED)
endif()

find_package(GTest REQUIRED)
find_package(Threads REQUIRED)

# ---------- 2. 公共编译选项 ----------
add_library(common_settings INTERFACE)
target_compile_definitions(common_settings INTERFACE ASIO_STANDALONE)
if(WIN32)
    target_compile_definitions(common_settings INTERFACE
        _WIN32_WINNT=0x0A00
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
endif()
if(MSVC)
    target_compile_options(common_settings INTERFACE /utf-8 /W4 /permissive-)
else()
    target_compile_options(common_settings INTERFACE -Wall -Wextra)
endif()

# ---------- 3. Protobuf 协议代码生成目标 ----------
set(GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN_DIR})
add_library(battle_proto STATIC proto/battle.proto)
target_link_libraries(battle_proto PUBLIC protobuf::libprotobuf)
target_include_directories(battle_proto PUBLIC ${GEN_DIR} ${GEN_DIR}/proto)
protobuf_generate(TARGET battle_proto LANGUAGE cpp
                  IMPORT_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/proto
                  PROTOC_OUT_DIR ${GEN_DIR})

# ---------- 4. 核心基础库 bs_core (common + protocol + battle) ----------
add_library(bs_core STATIC
    src/common/Log.cpp
    src/common/Metrics.cpp
    src/protocol/BufferPool.cpp
    src/protocol/PacketCodec.cpp
    src/battle/Physics.cpp
    src/battle/BattleWorld.cpp
)
target_include_directories(bs_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(bs_core PUBLIC battle_proto common_settings)

# ---------- 5. 服务端网络与业务库 bs_server_lib ----------
add_library(bs_server_lib STATIC
    src/network/Session.cpp
    src/network/SessionManager.cpp
    src/network/TcpServer.cpp
    src/room/BattleRoom.cpp
    src/room/RoomManager.cpp
    src/server/MessageDispatcher.cpp
)
target_link_libraries(bs_server_lib PUBLIC bs_core asio::asio Threads::Threads common_settings)

# ---------- 6. 服务端可执行程序 ----------
add_executable(battle_server src/server/main.cpp)
target_link_libraries(battle_server PRIVATE bs_server_lib)

# ---------- 7. 压测机器人可执行程序 ----------
add_executable(bot_client bot/BotClient.cpp)
target_link_libraries(bot_client PRIVATE bs_core asio::asio Threads::Threads common_settings)

# ---------- 8. 单元测试与集成测试 ----------
add_executable(bs_tests
    tests/test_codec.cpp
    tests/test_safe_queue.cpp
    tests/test_object_pool.cpp
    tests/test_physics.cpp
    tests/test_battle_world.cpp
    tests/test_integration.cpp
)
target_link_libraries(bs_tests PRIVATE bs_server_lib GTest::gtest_main)

enable_testing()
include(GoogleTest)
gtest_discover_tests(bs_tests)
