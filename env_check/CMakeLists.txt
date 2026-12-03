cmake_minimum_required(VERSION 3.20)
project(EnvCheck LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------- Asio (standalone, header-only) ----------
find_package(asio CONFIG QUIET)              # vcpkg provides asio::asio
if(NOT TARGET asio::asio)                    # Ubuntu libasio-dev: headers only
    find_path(ASIO_INCLUDE_DIR asio.hpp REQUIRED)
    add_library(asio::asio INTERFACE IMPORTED)
    target_include_directories(asio::asio INTERFACE ${ASIO_INCLUDE_DIR})
endif()

# ---------- Protobuf ----------
find_package(Protobuf CONFIG QUIET)          # vcpkg / new protobuf ship a CMake config
if(NOT Protobuf_FOUND)
    find_package(Protobuf REQUIRED)          # fallback: CMake's FindProtobuf (Ubuntu apt)
endif()

# ---------- GoogleTest ----------
find_package(GTest REQUIRED)

# ---------- Generated proto library ----------
set(GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN_DIR})
add_library(proto_lib STATIC proto/hello.proto)
target_link_libraries(proto_lib PUBLIC protobuf::libprotobuf)
# Newer protobuf config writes to gen/, older CMake FindProtobuf writes to gen/proto/
target_include_directories(proto_lib PUBLIC ${GEN_DIR} ${GEN_DIR}/proto)
protobuf_generate(TARGET proto_lib LANGUAGE cpp
                  IMPORT_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/proto
                  PROTOC_OUT_DIR ${GEN_DIR})

# ---------- Common compile settings ----------
add_library(common_settings INTERFACE)
target_compile_definitions(common_settings INTERFACE ASIO_STANDALONE)
if(WIN32)
    target_compile_definitions(common_settings INTERFACE _WIN32_WINNT=0x0A00)
endif()
if(MSVC)
    target_compile_options(common_settings INTERFACE /utf-8 /W4)
else()
    target_compile_options(common_settings INTERFACE -Wall -Wextra)
endif()

find_package(Threads REQUIRED)

add_executable(env_check src/main.cpp)
target_link_libraries(env_check PRIVATE proto_lib asio::asio Threads::Threads common_settings)

add_executable(env_tests src/tests.cpp)
target_link_libraries(env_tests PRIVATE proto_lib GTest::gtest_main common_settings)

enable_testing()
include(GoogleTest)
gtest_discover_tests(env_tests)
