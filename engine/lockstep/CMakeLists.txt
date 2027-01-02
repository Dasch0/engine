cmake_minimum_required(VERSION 3.25)

project(lockstep
    VERSION 0.1.0
    DESCRIPTION "Deterministic per-frame ECS and rollback lockstep networking library built on GameNetworkingSockets and Jolt Physics"
    LANGUAGES C CXX
)

# Language & ABI defaults aligned with client stack (SDL3 + Diligent + Clay + RmlUi)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Ensure static libraries can link into shared engine/client modules
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Match dynamic MSVC CRT (/MD, /MDd) on Windows
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Project options
option(LOCKSTEP_DOUBLE_PRECISION "Enable Jolt double-precision world coordinates (RVec3)" ON)
option(LOCKSTEP_DETERMINISTIC "Enable Jolt cross-platform deterministic simulation" ON)

# Automatically use ccache when available
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
endif()

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# ------------------------------------------------------------------------------
# Dependencies
# ------------------------------------------------------------------------------

# 1. Jolt Physics (deterministic physics + StateRecorder rollback)
set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
set(TARGET_SAMPLES OFF CACHE BOOL "" FORCE)
set(TARGET_VIEWER OFF CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
set(DOUBLE_PRECISION ${LOCKSTEP_DOUBLE_PRECISION} CACHE BOOL "" FORCE)
set(CROSS_PLATFORM_DETERMINISTIC ${LOCKSTEP_DETERMINISTIC} CACHE BOOL "" FORCE)
set(JPH_USE_MTL OFF CACHE BOOL "" FORCE)
set(USE_SSE4_1 ON CACHE BOOL "" FORCE)
set(USE_SSE4_2 ON CACHE BOOL "" FORCE)
set(USE_AVX OFF CACHE BOOL "" FORCE)
set(USE_AVX2 OFF CACHE BOOL "" FORCE)
set(USE_AVX512 OFF CACHE BOOL "" FORCE)
set(USE_FMADD OFF CACHE BOOL "" FORCE)
set(USE_F16C OFF CACHE BOOL "" FORCE)
set(USE_LZCNT OFF CACHE BOOL "" FORCE)
set(USE_TZCNT OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    JoltPhysics
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG        v5.7.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  Build
)

# 2. GameNetworkingSockets (UDP transport, reliability, encryption, pacing)
set(BUILD_STATIC_LIB ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_TOOLS OFF CACHE BOOL "" FORCE)
if(WIN32)
    set(USE_CRYPTO "BCrypt" CACHE STRING "" FORCE)
else()
    set(USE_CRYPTO "OpenSSL" CACHE STRING "" FORCE)
endif()
set(USE_STEAMWEBRTC OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    GameNetworkingSockets
    GIT_REPOSITORY https://github.com/ValveSoftware/GameNetworkingSockets.git
    GIT_TAG        v1.6.1
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(JoltPhysics GameNetworkingSockets)

# ------------------------------------------------------------------------------
# lockstep library
# ------------------------------------------------------------------------------
add_library(lockstep STATIC
    src/bitstream.cpp
    src/heap.cpp
    src/frame.cpp
    src/physics.cpp
    src/gns.cpp
    src/protocol.cpp
    src/relay.cpp
    src/world.cpp
)
add_library(lockstep::lockstep ALIAS lockstep)

target_compile_features(lockstep PUBLIC cxx_std_20)

target_include_directories(lockstep
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_link_libraries(lockstep
    PUBLIC
        Jolt
        GameNetworkingSockets::static
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(lockstep PRIVATE -Wall -Wextra -Wpedantic)
    if(LOCKSTEP_DETERMINISTIC)
        target_compile_options(lockstep PUBLIC -ffp-contract=off)
    endif()
elseif(MSVC)
    target_compile_options(lockstep PRIVATE /W4 /utf-8 /Zc:__cplusplus)
    if(LOCKSTEP_DETERMINISTIC)
        target_compile_options(lockstep PUBLIC /fp:precise)
    endif()
endif()
