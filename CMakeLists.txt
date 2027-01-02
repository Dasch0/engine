cmake_minimum_required(VERSION 3.25)

project(rts_engine
    VERSION 0.1.0
    LANGUAGES C CXX
)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

FetchContent_Declare(
    ufbx
    GIT_REPOSITORY https://github.com/ufbx/ufbx.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE
)

FetchContent_Declare(
    stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE
)

FetchContent_Declare(
    miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG        0.11.22
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _none
)

set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    meshoptimizer
    GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
    GIT_TAG        v1.0
    GIT_SHALLOW    TRUE
)

set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG        release-3.2.10
    GIT_SHALLOW    TRUE
)

set(DILIGENT_NO_DIRECT3D11 ON CACHE BOOL "" FORCE)
set(DILIGENT_NO_DIRECT3D12 ON CACHE BOOL "" FORCE)
set(DILIGENT_NO_OPENGL ON CACHE BOOL "" FORCE)
set(DILIGENT_NO_METAL ON CACHE BOOL "" FORCE)
set(DILIGENT_NO_WEBGPU ON CACHE BOOL "" FORCE)
set(DILIGENT_NO_VULKAN OFF CACHE BOOL "" FORCE)
set(DILIGENT_NO_GLSLANG OFF CACHE BOOL "" FORCE)
set(DILIGENT_NO_HLSL OFF CACHE BOOL "" FORCE)
set(DILIGENT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(DILIGENT_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(DILIGENT_INSTALL_CORE OFF CACHE BOOL "" FORCE)
set(DILIGENT_NO_FORMAT_VALIDATION ON CACHE BOOL "" FORCE)
set(DILIGENT_MSVC_RELEASE_COMPILE_OPTIONS "/GL" CACHE STRING "" FORCE)
FetchContent_Declare(
    DiligentCore
    GIT_REPOSITORY https://github.com/DiligentGraphics/DiligentCore.git
    GIT_TAG        v2.5.6
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES_RECURSE TRUE
    SOURCE_DIR     ${CMAKE_CURRENT_BINARY_DIR}/_deps/DiligentCore
)

set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    freetype
    GIT_REPOSITORY https://github.com/freetype/freetype.git
    GIT_TAG        VER-2-13-3
    GIT_SHALLOW    TRUE
)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(RMLUI_SAMPLES OFF CACHE BOOL "" FORCE)
set(RMLUI_TESTS OFF CACHE BOOL "" FORCE)
set(RMLUI_BACKEND "auto" CACHE STRING "" FORCE)
set(RMLUI_SVG_PLUGIN OFF CACHE BOOL "" FORCE)
set(RMLUI_LOTTIE_PLUGIN OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    rmlui
    GIT_REPOSITORY https://github.com/mikke89/RmlUi.git
    GIT_TAG        6.3
    GIT_SHALLOW    TRUE
)

if(APPLE AND EXISTS "/opt/homebrew/include/vulkan/vulkan.h")
    set(Vulkan_INCLUDE_DIR "/opt/homebrew/include" CACHE PATH "" FORCE)
    set(Vulkan_LIBRARY "/opt/homebrew/lib/libvulkan.dylib" CACHE FILEPATH "" FORCE)
endif()

FetchContent_MakeAvailable(ufbx stb miniaudio meshoptimizer SDL3 DiligentCore freetype)
if(TARGET Diligent-BuildSettings)
    get_target_property(_diligent_opts Diligent-BuildSettings INTERFACE_COMPILE_OPTIONS)
    if(_diligent_opts)
        string(REPLACE ";-mavx2" "" _diligent_opts "${_diligent_opts}")
        string(REPLACE "-mavx2" "" _diligent_opts "${_diligent_opts}")
        set_target_properties(Diligent-BuildSettings PROPERTIES INTERFACE_COMPILE_OPTIONS "${_diligent_opts}")
    endif()
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # DiligentCore v2.5.6 bundles glslang headers that omit <cstdint> under GCC 13+
    foreach(t SPIRV glslang MachineIndependent)
        if(TARGET ${t})
            target_compile_options(${t} PRIVATE -include cstdint)
        endif()
    endforeach()
endif()
if(TARGET freetype AND NOT TARGET Freetype::Freetype)
    add_library(Freetype::Freetype ALIAS freetype)
endif()
set(CMAKE_DISABLE_FIND_PACKAGE_Freetype ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(rmlui)

add_subdirectory(engine/lockstep)

# --- Engine Static Library ---
add_library(rts_engine STATIC
    engine/audio/miniaudio_impl.c
    engine/audio/audio.cpp
    engine/core/config.cpp
    engine/core/gpu.cpp
    engine/core/input.cpp
    engine/core/sim.cpp
    engine/sim/movement.cpp
    engine/sim/sensors.cpp
    engine/sim/replay.cpp
    engine/assets/asset_loader.cpp
    engine/editor/model_viewer.cpp
    engine/render/shadows.cpp
    engine/render/ao.cpp
    engine/render/models.cpp
    engine/render/volumes.cpp
    engine/render/terrain.cpp
    engine/render/lines.cpp
    engine/render/ui.cpp
    engine/render/renderer.cpp
    ${rmlui_SOURCE_DIR}/Backends/RmlUi_Platform_SDL.cpp
)
if(MSVC)
    set_source_files_properties(
        engine/audio/miniaudio_impl.c
        ${rmlui_SOURCE_DIR}/Backends/RmlUi_Platform_SDL.cpp
        PROPERTIES COMPILE_OPTIONS "/w"
    )
else()
    set_source_files_properties(
        engine/audio/miniaudio_impl.c
        ${rmlui_SOURCE_DIR}/Backends/RmlUi_Platform_SDL.cpp
        PROPERTIES COMPILE_OPTIONS "-w"
    )
endif()

target_include_directories(rts_engine
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/engine
        ${stb_SOURCE_DIR}
        ${rmlui_SOURCE_DIR}/Backends
    PRIVATE
        ${miniaudio_SOURCE_DIR}
)
if(Vulkan_INCLUDE_DIR)
    target_include_directories(rts_engine PUBLIC ${Vulkan_INCLUDE_DIR})
endif()

if(APPLE)
    set(RTS_DILIGENT_VK_TARGET Diligent-GraphicsEngineVk-shared)
else()
    set(RTS_DILIGENT_VK_TARGET Diligent-GraphicsEngineVk-static)
endif()

target_link_libraries(rts_engine
    PUBLIC
        lockstep::lockstep
        SDL3::SDL3-static
        ${RTS_DILIGENT_VK_TARGET}
        Diligent-Common
        Diligent-GraphicsAccessories
        Diligent-GraphicsTools
        RmlUi::Core
)

target_compile_definitions(rts_engine
    PUBLIC
        RTS_SHADERS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        RTS_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/content"
        RMLUI_SDL_VERSION_MAJOR=3
)

if(WIN32)
    target_compile_definitions(rts_engine PUBLIC
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        _CRT_SECURE_NO_WARNINGS
    )
endif()

if(APPLE)
    target_link_libraries(rts_engine PUBLIC
        "-framework Cocoa"
        "-framework Metal"
        "-framework QuartzCore"
    )
    find_library(VULKAN_LIB NAMES vulkan MoltenVK HINTS /opt/homebrew/lib /usr/local/lib)
    if(VULKAN_LIB)
        target_link_libraries(rts_engine PUBLIC ${VULKAN_LIB})
    endif()
elseif(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(rts_engine PUBLIC Threads::Threads ${CMAKE_DL_LIBS} m)
endif()

# --- Game Executable ---
add_executable(rts_game
    game/main.cpp
    game/deck.cpp
    game/lobby.cpp
    game/ai_script.cpp
    game/scenario.cpp
    game/game_sim.cpp
)
target_include_directories(rts_game PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/game)
target_link_libraries(rts_game PRIVATE rts_engine)
if(APPLE)
    set_target_properties(rts_game PROPERTIES BUILD_RPATH "/opt/homebrew/lib;/usr/local/lib")
elseif(WIN32)
    target_link_libraries(rts_game PRIVATE ws2_32 iphlpapi)
endif()

# --- Artist & Map Tools ---
add_executable(cook_mesh
    tools/cook_mesh.cpp
    ${ufbx_SOURCE_DIR}/ufbx.c
)
target_include_directories(cook_mesh PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/assets
    ${ufbx_SOURCE_DIR}
    ${meshoptimizer_SOURCE_DIR}/demo
)
target_link_libraries(cook_mesh PRIVATE meshoptimizer)
if(MSVC)
    set_source_files_properties(${ufbx_SOURCE_DIR}/ufbx.c PROPERTIES COMPILE_OPTIONS "/w")
else()
    set_source_files_properties(${ufbx_SOURCE_DIR}/ufbx.c PROPERTIES COMPILE_OPTIONS "-w")
endif()

add_library(bc4_enc SHARED
    tools/bc4_enc.cpp
)

add_executable(cook_msdf
    tools/cook_msdf.cpp
)
target_include_directories(cook_msdf PRIVATE ${stb_SOURCE_DIR})

add_executable(run_scenario
    tools/run_scenario.cpp
    game/deck.cpp
    game/ai_script.cpp
    game/scenario.cpp
    game/game_sim.cpp
)
target_include_directories(run_scenario PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/game)
target_link_libraries(run_scenario PRIVATE rts_engine)
if(APPLE)
    set_target_properties(run_scenario PROPERTIES BUILD_RPATH "/opt/homebrew/lib;/usr/local/lib")
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    foreach(t rts_engine rts_game cook_mesh bc4_enc cook_msdf run_scenario)
        target_compile_options(${t} PRIVATE -Wall -Wextra)
    endforeach()
elseif(MSVC)
    foreach(t rts_engine rts_game cook_mesh bc4_enc cook_msdf run_scenario)
        target_compile_options(${t} PRIVATE /utf-8 /Zc:__cplusplus /EHsc /MP)
    endforeach()
    foreach(t cook_mesh bc4_enc cook_msdf)
        target_compile_definitions(${t} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    endforeach()
endif()
