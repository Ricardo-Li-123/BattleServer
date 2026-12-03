cmake_minimum_required(VERSION 3.20)
project(BattleServer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---------- Asio (standalone, header-only) ----------
find_package(asio CONFIG QUIET)
if(NOT TARGET asio::asio)
    find_path(ASIO_INCLUDE_DIR asio.hpp REQUIRED)
    add_library(asio::asio INTERFACE IMPORTED)
    target_include_directories(asio::asio INTERFACE ${ASIO_INCLUDE_DIR})
endif()

# ---------- Protobuf ----------
find_package(Protobuf CONFIG QUIET)
if(NOT Protobuf_FOUND)
    find_package(Protobuf REQUIRED)
endif()

# ---------- GoogleTest ----------
find_package(GTest REQUIRED)

# ---------- Threads ----------
find_package(Threads REQUIRED)

# ---------- Common compile settings ----------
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

# ---------- Generated Protobuf library ----------
set(GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN_DIR})
add_library(battle_proto STATIC proto/battle.proto)
target_link_libraries(battle_proto PUBLIC protobuf::libprotobuf)
# Newer protobuf config writes to gen/, older FindProtobuf writes to gen/proto/
target_include_directories(battle_proto PUBLIC ${GEN_DIR} ${GEN_DIR}/proto)
protobuf_generate(TARGET battle_proto LANGUAGE cpp
                  IMPORT_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/proto
                  PROTOC_OUT_DIR ${GEN_DIR})

# ---------- Core library (common + protocol [+ battle in Phase 3]) ----------
add_library(bs_core STATIC
    src/common/Log.cpp
    src/protocol/PacketCodec.cpp
)
target_include_directories(bs_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(bs_core PUBLIC battle_proto common_settings)

# ---------- Server executable ----------
add_executable(battle_server src/server/main.cpp)
target_link_libraries(battle_server PRIVATE bs_core Threads::Threads common_settings)

# ---------- Unit tests ----------
add_executable(bs_tests
    tests/test_codec.cpp
)
target_link_libraries(bs_tests PRIVATE bs_core GTest::gtest_main Threads::Threads common_settings)

enable_testing()
include(GoogleTest)
gtest_discover_tests(bs_tests)
