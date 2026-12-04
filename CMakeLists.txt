# ==============================================================================
# BattleServer 顶层构建脚本 (CMakeLists.txt)
#
# 初学者导读：
#   CMake 不直接编译代码，而是根据本文件生成各平台真正的构建工程：
#   - Windows 下生成 Visual Studio (.sln / .vcxproj) 工程
#   - Linux/WSL 下生成 Ninja 构建文件
#   配合根目录的 CMakePresets.json，只需运行 `cmake --preset <名称>` 即可。
# ==============================================================================

cmake_minimum_required(VERSION 3.20)
project(BattleServer LANGUAGES CXX)

# 统一使用 C++17 标准，并关闭编译器特有的非标准扩展（保证跨平台一致性）
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---------- 1. 查找第三方依赖库 ----------

# Asio：异步网络库（本项目使用不依赖 Boost 的 Standalone Asio 纯头文件版）
# Windows 通过 vcpkg 提供 asio::asio；Ubuntu apt 安装的 libasio-dev 只有头文件，
# 因此找不到 CONFIG 时手动创建一个 INTERFACE 虚拟目标供下游统一链接。
find_package(asio CONFIG QUIET)
if(NOT TARGET asio::asio)
    find_path(ASIO_INCLUDE_DIR asio.hpp REQUIRED)
    add_library(asio::asio INTERFACE IMPORTED)
    target_include_directories(asio::asio INTERFACE ${ASIO_INCLUDE_DIR})
endif()

# Protobuf：Google 序列化框架，用于把结构化消息转成紧凑的二进制字节流
find_package(Protobuf CONFIG QUIET)
if(NOT Protobuf_FOUND)
    find_package(Protobuf REQUIRED)
endif()

# GoogleTest：C++ 单元测试框架
find_package(GTest REQUIRED)

# Threads：系统线程库（Linux 下对应 -pthread）
find_package(Threads REQUIRED)

# ---------- 2. 公共编译选项（INTERFACE 目标只传递选项，不生成实体库） ----------
add_library(common_settings INTERFACE)
target_compile_definitions(common_settings INTERFACE ASIO_STANDALONE)
if(WIN32)
    target_compile_definitions(common_settings INTERFACE
        _WIN32_WINNT=0x0A00   # 告诉 Asio 目标系统为 Windows 10+
        NOMINMAX              # 防止 Windows.h 宏污染 std::min / std::max
        WIN32_LEAN_AND_MEAN   # 精简 Windows.h，加快编译速度
    )
endif()
if(MSVC)
    # /utf-8: 源码与执行字符集均按 UTF-8；/W4: 高警告级别；/permissive-: 严格标准合规
    target_compile_options(common_settings INTERFACE /utf-8 /W4 /permissive-)
else()
    target_compile_options(common_settings INTERFACE -Wall -Wextra)
endif()

# ---------- 3. Protobuf 协议代码生成目标 ----------
# 构建时自动调用 protoc 编译器，将 proto/battle.proto 生成为 C++ 的 .pb.h 和 .pb.cc。
# 注意：生成文件放在当前构建目录 (build/<preset>/gen) 下，不污染源码目录，
# 这样 Windows 和 WSL 可以各自用自己的 protoc 生成匹配版本的代码，互不冲突。
set(GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN_DIR})
add_library(battle_proto STATIC proto/battle.proto)
target_link_libraries(battle_proto PUBLIC protobuf::libprotobuf)
# 新版 protobuf CMake 脚本输出到 gen/，Ubuntu 旧版 FindProtobuf 输出到 gen/proto/，两个都加上
target_include_directories(battle_proto PUBLIC ${GEN_DIR} ${GEN_DIR}/proto)
protobuf_generate(TARGET battle_proto LANGUAGE cpp
                  IMPORT_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/proto
                  PROTOC_OUT_DIR ${GEN_DIR})

# ---------- 4. 核心基础库 bs_core ----------
# 包含公共工具 (common/) 和协议帧编解码 (protocol/)；后续还会加入纯战斗逻辑 (battle/)。
# 抽成静态库的好处是：服务端、压测机器人、单元测试都可以直接复用，无需重复编译。
add_library(bs_core STATIC
    src/common/Log.cpp
    src/protocol/PacketCodec.cpp
)
target_include_directories(bs_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(bs_core PUBLIC battle_proto common_settings)

# ---------- 5. 服务端可执行程序 ----------
add_executable(battle_server src/server/main.cpp)
target_link_libraries(battle_server PRIVATE bs_core Threads::Threads common_settings)

# ---------- 6. 单元测试可执行程序 ----------
add_executable(bs_tests
    tests/test_codec.cpp
)
target_link_libraries(bs_tests PRIVATE bs_core GTest::gtest_main Threads::Threads common_settings)

# 启用 CTest 并将 GoogleTest 用例自动注册到 `ctest` 命令中
enable_testing()
include(GoogleTest)
gtest_discover_tests(bs_tests)
