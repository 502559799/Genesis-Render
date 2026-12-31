# ============================================================================
#  Genesis Render 2.0 - cross platform build (Linux / macOS)
#
#  Options
#    GENESIS_BACKEND_OPENGL   build the OpenGL 4.1 backend            (default ON)
#    GENESIS_BACKEND_VULKAN   build the Vulkan backend                (default ON)
#    GENESIS_BACKEND_METAL    build the Metal backend                 (default ON on macOS)
#    GENESIS_BUILD_DEMO       build the demo application              (default ON)
#    GENESIS_BUILD_TESTS      build the unit / render test suite      (default ON)
#    GENESIS_LEGACY_DEMO1     build the original macOS camera demo    (default OFF, APPLE only)
#    GENESIS_REBUILD_SHADERS  re-run scripts/build_shaders.py at build time (AUTO|ON|OFF)
#    GENESIS_VULKAN_VALIDATION enable Vulkan validation layers in the demo  (default OFF)
# ============================================================================
cmake_minimum_required(VERSION 3.16)

project(GenesisRender
        VERSION 2.0.0
        DESCRIPTION "Genesis Render - cross platform ECS rendering engine (OpenGL + Vulkan + Metal, PBR/IBL)"
        LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)

# Local dependency prefix produced by scripts/fetch_deps.sh (SDL2 / Vulkan
# headers, V8).  Keeping it outside the source tree lets a checkout build
# without system packages while still preferring normal system installs.
# Guard against Linux ELF ../deps/prefix accidentally polluting macOS builds.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../deps/prefix" AND NOT APPLE AND NOT ANDROID)
    list(PREPEND CMAKE_PREFIX_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../deps/prefix")
endif()

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(GENESIS_BACKEND_OPENGL "Build the OpenGL backend" ON)
option(GENESIS_BACKEND_VULKAN "Build the Vulkan backend" ON)
option(GENESIS_BACKEND_WEBGPU "Build the WebGPU (wgpu-native / Dawn) backend" ON)
option(GENESIS_ENABLE_TRACY "Enable Tracy profiler client instrumentation (v0.14+)" OFF)
# Asset root baked into the demo/tests.  Cross builds (Emscripten MEMFS) override
# this to the in-browser preload path, e.g. -DGENESIS_ASSET_DIR=/assets.
set(GENESIS_ASSET_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets" CACHE PATH
    "Asset directory compiled into binaries (runtime --asset-dir overrides)")
option(GENESIS_BUILD_DEMO "Build the demo application" ON)
option(GENESIS_BUILD_EDITOR "Build the standalone Godot 4 style Genesis Editor" ON)
option(GENESIS_BUILD_TESTS "Build the test suite" ON)
option(GENESIS_BUILD_TOOLS "Build offline hybrid BVH/asset tools" ON)
option(GENESIS_ENABLE_JS "Embed V8 and build the JavaScript scripting system" ON)
option(GENESIS_LEGACY_DEMO1 "Build the legacy macOS camera demo" OFF)
option(GENESIS_VULKAN_VALIDATION "Enable Vulkan validation layers by default" OFF)
set(GENESIS_REBUILD_SHADERS "AUTO" CACHE STRING "Regenerate shader headers: AUTO|ON|OFF")

# Metal is only available on macOS; force it to OFF elsewhere and turn it on
# by default on Apple so the three backends are available there.
if(APPLE)
    set(_metal_default ON)
else()
    set(_metal_default OFF)
endif()
option(GENESIS_BACKEND_METAL "Build the Metal backend (macOS only)" ${_metal_default})
if(NOT APPLE)
    set(GENESIS_BACKEND_METAL OFF CACHE BOOL "Build the Metal backend (macOS only)" FORCE)
endif()

# ---------------------------------------------------------------------------
# Emscripten / browser target (emcmake cmake ...).
#
# The browser build ships ONLY the WebGPU backend (emdawnwebgpu port), uses the
# SDL2 + zlib ports instead of host packages, and drops optional native deps
# (V8, FFmpeg, Tracy, tests).  Desktop configure paths are untouched because
# EMSCRIPTEN is only set by the Emscripten toolchain file.
# ---------------------------------------------------------------------------
if(EMSCRIPTEN)
    set(GENESIS_BACKEND_OPENGL OFF CACHE BOOL "" FORCE)
    set(GENESIS_BACKEND_VULKAN OFF CACHE BOOL "" FORCE)
    set(GENESIS_BACKEND_METAL OFF CACHE BOOL "" FORCE)
    set(GENESIS_BACKEND_WEBGPU ON  CACHE BOOL "" FORCE)
    set(GENESIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(GENESIS_ENABLE_JS OFF CACHE BOOL "" FORCE)
    set(GENESIS_ENABLE_FFMPEG OFF CACHE BOOL "" FORCE)
    set(GENESIS_ENABLE_TRACY OFF CACHE BOOL "" FORCE)
    set(GENESIS_BUILD_DEMO ON CACHE BOOL "" FORCE)
    if(NOT GENESIS_WEB_STAGE)
        set(GENESIS_WEB_STAGE "${CMAKE_BINARY_DIR}/web-stage" CACHE PATH
            "Directory containing assets/ staged by scripts/web_stage_assets.sh")
    endif()
    # In-browser MEMFS mount point produced by --preload-file.  build_web.sh also
    # passes this explicitly; force it so a stale host path in the cache cannot
    # leak into the wasm build.
    set(GENESIS_ASSET_DIR "/assets" CACHE PATH "Browser MEMFS asset root" FORCE)
    # Selectable WebGPU port flag (new emsdk: --use-port=emdawnwebgpu; older:
    # -sUSE_WEBGPU=1).  Override with -DGENESIS_EM_WEBGPU_FLAG=... if needed.
    set(GENESIS_EM_WEBGPU_FLAG "--use-port=emdawnwebgpu" CACHE STRING
        "emcc flag enabling the WebGPU (emdawnwebgpu) port")
endif()

if(IOS OR ANDROID)
    include(GenesisMobile)
endif()

if(NOT GENESIS_BACKEND_OPENGL AND NOT GENESIS_BACKEND_VULKAN AND NOT GENESIS_BACKEND_METAL
   AND NOT GENESIS_BACKEND_WEBGPU)
    message(FATAL_ERROR "At least one rendering backend must be enabled")
endif()

# ---------------------------------------------------------------------------
# Platform detection
# ---------------------------------------------------------------------------
set(GENESIS_PLATFORM_MACOS FALSE)
set(GENESIS_PLATFORM_LINUX FALSE)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(GENESIS_PLATFORM_MACOS TRUE)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(GENESIS_PLATFORM_LINUX TRUE)
elseif(NOT IOS AND NOT ANDROID)
    message(WARNING "Genesis Render is validated on Linux and macOS; building for ${CMAKE_SYSTEM_NAME}")
endif()

message(STATUS "----------------------------------------------------------")
message(STATUS " Genesis Render ${PROJECT_VERSION}")
message(STATUS "   platform : ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}")
message(STATUS "   compiler : ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "   build    : ${CMAKE_BUILD_TYPE}")
message(STATUS "   backends : OpenGL=${GENESIS_BACKEND_OPENGL} Vulkan=${GENESIS_BACKEND_VULKAN} Metal=${GENESIS_BACKEND_METAL} WebGPU=${GENESIS_BACKEND_WEBGPU} Tracy=${GENESIS_ENABLE_TRACY}")
message(STATUS "----------------------------------------------------------")

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
if(EMSCRIPTEN)
    # -----------------------------------------------------------------------
    # Browser: SDL2 / zlib / WebGPU come from Emscripten ports, not the host.
    # The interface target propagates the port flags to engine + demo.
    # -----------------------------------------------------------------------
    add_library(GenesisEmPorts INTERFACE)
    target_compile_options(GenesisEmPorts INTERFACE
        "-sUSE_SDL=2" "-sUSE_ZLIB=1" "${GENESIS_EM_WEBGPU_FLAG}")
    target_link_options(GenesisEmPorts INTERFACE
        "-sUSE_SDL=2" "-sUSE_ZLIB=1" "${GENESIS_EM_WEBGPU_FLAG}")
    set(GENESIS_SDL_TARGET GenesisEmPorts)
    message(STATUS "Emscripten ports: SDL2 + zlib + ${GENESIS_EM_WEBGPU_FLAG}")
elseif(IOS OR ANDROID)
    find_package(Threads REQUIRED)
    find_package(ZLIB REQUIRED)
    set(GENESIS_SDL_TARGET SDL2::SDL2)
else()

find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
find_package(CURL QUIET)

# SDL2: try the CMake package first, then pkg-config, then a manual search.
find_package(SDL2 QUIET)
if(NOT SDL2_FOUND)
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(SDL2_PC QUIET sdl2)
    endif()
    if(SDL2_PC_FOUND)
        set(SDL2_FOUND TRUE)
        set(SDL2_INCLUDE_DIRS ${SDL2_PC_INCLUDE_DIRS})
        set(SDL2_LIBRARIES ${SDL2_PC_LIBRARIES})
        message(STATUS "SDL2 found via pkg-config: ${SDL2_LIBRARIES}")
    else()
        find_path(SDL2_INCLUDE_DIR SDL.h PATH_SUFFIXES SDL2 include/SDL2)
        find_library(SDL2_LIBRARY NAMES SDL2)
        if(SDL2_INCLUDE_DIR AND SDL2_LIBRARY)
            set(SDL2_FOUND TRUE)
            set(SDL2_INCLUDE_DIRS ${SDL2_INCLUDE_DIR})
            set(SDL2_LIBRARIES ${SDL2_LIBRARY})
            message(STATUS "SDL2 found manually: ${SDL2_LIBRARY}")
        endif()
    endif()
endif()
if(NOT SDL2_FOUND)
    message(FATAL_ERROR "SDL2 is required. Linux: apt install libsdl2-dev | macOS: brew install sdl2")
endif()

if(TARGET SDL2::SDL2)
    set(GENESIS_SDL_TARGET SDL2::SDL2)
else()
    add_library(GenesisSDL2 INTERFACE)
    target_include_directories(GenesisSDL2 INTERFACE ${SDL2_INCLUDE_DIRS})
    target_link_libraries(GenesisSDL2 INTERFACE ${SDL2_LIBRARIES})
    set(GENESIS_SDL_TARGET GenesisSDL2)
endif()

endif() # NOT EMSCRIPTEN (host Threads/ZLIB/SDL2 discovery)

# Vulkan (optional - the build degrades to OpenGL only when missing)
if(GENESIS_BACKEND_VULKAN)
    find_package(Vulkan QUIET)
    if(NOT Vulkan_FOUND)
        find_path(VULKAN_INCLUDE_DIR vulkan/vulkan.h)
        find_library(VULKAN_LIBRARY NAMES vulkan vulkan-1)
        if(VULKAN_INCLUDE_DIR AND VULKAN_LIBRARY)
            set(Vulkan_FOUND TRUE)
            set(Vulkan_INCLUDE_DIRS ${VULKAN_INCLUDE_DIR})
            set(Vulkan_LIBRARIES ${VULKAN_LIBRARY})
        endif()
    endif()
    if(NOT Vulkan_FOUND)
        message(WARNING "Vulkan SDK not found - disabling the Vulkan backend")
        set(GENESIS_BACKEND_VULKAN OFF)
    else()
        message(STATUS "Vulkan found: ${Vulkan_LIBRARIES}")
    endif()
endif()

# ---------------------------------------------------------------------------
# WebGPU vendor selection
#
#   Emscripten : emdawnwebgpu port (headers + JS bridge from the port flag).
#   Dawn native: -DGENESIS_WEBGPU_DAWN=ON, located via GENESIS_DAWN_ROOT /
#                cmake/FindDawn.cmake (scripts/fetch_dawn.sh prepares it).
#   wgpu-native: default desktop distribution (webgpu.h + libwgpu_native),
#                fetched with scripts/fetch_webgpu.sh / GENESIS_WGPU_ROOT.
#
# The same RHI sources build all three; vendor differences are concentrated in
# src/genesis/rhi/webgpu/webgpu_platform.h.
# ---------------------------------------------------------------------------
option(GENESIS_WEBGPU_DAWN "Build the WebGPU backend against Google Dawn (native) instead of wgpu-native" OFF)

if(GENESIS_BACKEND_WEBGPU AND EMSCRIPTEN)
    # Headers and implementation come from ${GENESIS_EM_WEBGPU_FLAG} on the
    # GenesisEmPorts interface target; nothing to find on the host.
    set(GENESIS_WGPU_VENDOR "emdawnwebgpu" CACHE INTERNAL "")
    message(STATUS "WebGPU: Emscripten ${GENESIS_EM_WEBGPU_FLAG} port")
elseif(GENESIS_BACKEND_WEBGPU AND GENESIS_WEBGPU_DAWN)
    set(GENESIS_WGPU_VENDOR "dawn" CACHE INTERNAL "")
    list(PREPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
    if(NOT GENESIS_DAWN_ROOT AND DEFINED ENV{DAWN_ROOT})
        set(GENESIS_DAWN_ROOT "$ENV{DAWN_ROOT}" CACHE PATH "Dawn install/build root")
    endif()
    find_package(Dawn REQUIRED) # provides dawn::webgpu / dawn_native or variables
    message(STATUS "WebGPU: Dawn native (includes: ${GENESIS_DAWN_INCLUDE_DIRS}, libs: ${GENESIS_DAWN_LIBRARIES})")
elseif(GENESIS_BACKEND_WEBGPU)
    set(GENESIS_WGPU_VENDOR "wgpu-native" CACHE INTERNAL "")
    if(NOT GENESIS_WGPU_ROOT)
        foreach(_wgpu_guess
                "$ENV{WGPU_NATIVE_ROOT}"
                "$ENV{WGPU_ROOT}"
                "${CMAKE_CURRENT_SOURCE_DIR}/../deps/wgpu-native"
                "${CMAKE_CURRENT_SOURCE_DIR}/../deps"
                "$ENV{HOME}/Downloads/deps/wgpu-native"
                "$ENV{HOME}/Downloads/Genesis-ogive/deps/wgpu-native")
            if(_wgpu_guess AND EXISTS "${_wgpu_guess}/include/webgpu/webgpu.h")
                set(GENESIS_WGPU_ROOT "${_wgpu_guess}" CACHE PATH "wgpu-native distribution root" FORCE)
                break()
            endif()
        endforeach()
    endif()
    find_path(GENESIS_WGPU_INCLUDE_DIR webgpu/webgpu.h
              HINTS ${GENESIS_WGPU_ROOT}/include)
    if(APPLE)
        find_library(GENESIS_WGPU_LIBRARY NAMES wgpu_native libwgpu_native
                     HINTS ${GENESIS_WGPU_ROOT}/lib ${GENESIS_WGPU_ROOT}/lib/macos-aarch64-release)
    elseif(WIN32)
        find_library(GENESIS_WGPU_LIBRARY NAMES wgpu_native
                     HINTS ${GENESIS_WGPU_ROOT}/lib ${GENESIS_WGPU_ROOT}/lib/windows-x86_64-release)
    else()
        find_library(GENESIS_WGPU_LIBRARY NAMES wgpu_native
                     HINTS ${GENESIS_WGPU_ROOT}/lib ${GENESIS_WGPU_ROOT}/lib/linux-x86_64-release)
    endif()
    if(NOT GENESIS_WGPU_INCLUDE_DIR OR NOT GENESIS_WGPU_LIBRARY)
        message(WARNING "wgpu-native not found (set GENESIS_WGPU_ROOT or run scripts/fetch_webgpu.sh) - disabling WebGPU backend")
        set(GENESIS_BACKEND_WEBGPU OFF)
    else()
        message(STATUS "WebGPU (wgpu-native) found: ${GENESIS_WGPU_LIBRARY}")
    endif()
endif()

# ---------------------------------------------------------------------------
# V8 (JavaScript scripting)
#
# The build is deliberately dependency-injection friendly: point
# GENESIS_V8_ROOT at a prefix that contains include/node/v8.h and a libnode /
# libv8 shared library (see scripts/fetch_deps.sh).  When it is missing the
# engine still builds and the demo simply reports that JS is unavailable.
# ---------------------------------------------------------------------------
# (Do not pre-declare the two cache entries: find_path/find_library only run
#  when their output variable is unset or ends in -NOTFOUND.)
if(NOT GENESIS_V8_ROOT AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../deps/prefix/include/node/v8.h")
    set(GENESIS_V8_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../deps/prefix" CACHE PATH "V8 dependency prefix")
endif()
if(GENESIS_ENABLE_JS)
    if(NOT GENESIS_V8_INCLUDE_DIR)
        find_path(GENESIS_V8_INCLUDE_DIR v8.h
                  HINTS ${GENESIS_V8_ROOT}/include/node ${GENESIS_V8_ROOT}/include)
    endif()
    if(NOT GENESIS_V8_LIBRARY)
        find_library(GENESIS_V8_LIBRARY NAMES node v8
                     HINTS ${GENESIS_V8_ROOT}/lib ${GENESIS_V8_ROOT}/lib64)
    endif()
    if(GENESIS_V8_INCLUDE_DIR AND GENESIS_V8_LIBRARY)
        message(STATUS "V8 found: ${GENESIS_V8_LIBRARY} (headers ${GENESIS_V8_INCLUDE_DIR})")
    else()
        message(WARNING "V8 not found - JavaScript scripting disabled (set GENESIS_V8_ROOT)")
        set(GENESIS_ENABLE_JS OFF)
    endif()
endif()

# ---------------------------------------------------------------------------
# FFmpeg (libavcodec / libavformat / libswscale / libswresample)
#
# Used directly, in-process, for H.264 encode/decode and audio/video playback.
# No subprocess is spawned at run time.
# ---------------------------------------------------------------------------
option(GENESIS_ENABLE_FFMPEG "Use libavcodec/libavformat directly (no subprocess)" ON)
if(GENESIS_ENABLE_FFMPEG)
    find_path(GENESIS_FFMPEG_INCLUDE_DIR libavcodec/avcodec.h
              HINTS ${GENESIS_FFMPEG_ROOT}/include ${CMAKE_CURRENT_SOURCE_DIR}/../deps/prefix/include
                    /opt/homebrew/include /usr/local/include)
    set(_ffmpeg_libs "")
    foreach(_lib avcodec avformat avutil swscale swresample)
        find_library(GENESIS_FFMPEG_${_lib}_LIBRARY NAMES ${_lib}
                     HINTS ${GENESIS_FFMPEG_ROOT}/lib ${CMAKE_CURRENT_SOURCE_DIR}/../deps/prefix/lib
                           /opt/homebrew/lib /usr/local/lib)
        if(GENESIS_FFMPEG_${_lib}_LIBRARY)
            list(APPEND _ffmpeg_libs ${GENESIS_FFMPEG_${_lib}_LIBRARY})
        endif()
    endforeach()
    list(LENGTH _ffmpeg_libs _ffmpeg_count)
    if(GENESIS_FFMPEG_INCLUDE_DIR AND _ffmpeg_count EQUAL 5)
        message(STATUS "FFmpeg found: ${_ffmpeg_libs}")
        set(GENESIS_FFMPEG_FOUND TRUE)
    else()
        message(WARNING "FFmpeg development files not found - H.264 / media playback disabled (Raw/PNG still work)")
        set(GENESIS_FFMPEG_FOUND FALSE)
    endif()
endif()

# ---------------------------------------------------------------------------
# Shader code generation (GLSL -> SPIR-V header + GLSL header)
# ---------------------------------------------------------------------------
include(GenesisShaders)
genesis_configure_shaders()

# ---------------------------------------------------------------------------
# Third party sources compiled into the engine
# ---------------------------------------------------------------------------
set(GENESIS_EXTERNAL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/external)

set(IMGUI_SOURCES
    ${GENESIS_EXTERNAL_DIR}/imgui/imgui.cpp
    ${GENESIS_EXTERNAL_DIR}/imgui/imgui_draw.cpp
    ${GENESIS_EXTERNAL_DIR}/imgui/imgui_tables.cpp
    ${GENESIS_EXTERNAL_DIR}/imgui/imgui_widgets.cpp
    ${GENESIS_EXTERNAL_DIR}/imgui/imgui_demo.cpp
    ${GENESIS_EXTERNAL_DIR}/imgui/imgui_impl_sdl.cpp
)
# ImGui is rendered by the engine's own RHI renderer (src/genesis/ui), so no
# graphics API specific ImGui backend is compiled.

file(GLOB LUA_SOURCES CONFIGURE_DEPENDS ${GENESIS_EXTERNAL_DIR}/lua/*.c)

# Tracy profiler client (vendored 0.14.x under src/external/tracy).  Compiled
# only when GENESIS_ENABLE_TRACY=ON; otherwise the engine's GS_* profiling
# macros expand to nothing and TracyClient.cpp is not part of the build.
set(GENESIS_TRACY_SOURCES "")
if(GENESIS_ENABLE_TRACY)
    set(GENESIS_TRACY_DIR ${GENESIS_EXTERNAL_DIR}/tracy)
    if(EXISTS "${GENESIS_TRACY_DIR}/TracyClient.cpp")
        set(GENESIS_TRACY_SOURCES "${GENESIS_TRACY_DIR}/TracyClient.cpp")
        set_source_files_properties(${GENESIS_TRACY_SOURCES} PROPERTIES
            COMPILE_FLAGS "-w -DTRACY_ENABLE -DTRACY_ON_DEMAND")
        message(STATUS "Tracy client: ${GENESIS_TRACY_DIR} (on-demand)")
    else()
        message(WARNING "GENESIS_ENABLE_TRACY=ON but TracyClient.cpp missing under ${GENESIS_TRACY_DIR}")
        set(GENESIS_ENABLE_TRACY OFF)
    endif()
endif()

# ---------------------------------------------------------------------------
# Engine sources
# ---------------------------------------------------------------------------
file(GLOB_RECURSE GENESIS_ENGINE_SOURCES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/*.cpp
     ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/*.hpp
     ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/*.h)

set(GENESIS_GL_SOURCES "")
set(GENESIS_VK_SOURCES "")
set(GENESIS_WGPU_SOURCES "")
set(GENESIS_COMMON_SOURCES "")
foreach(src ${GENESIS_ENGINE_SOURCES})
    if(src MATCHES "/rhi/opengl/")
        list(APPEND GENESIS_GL_SOURCES ${src})
    elseif(src MATCHES "/rhi/vulkan/")
        list(APPEND GENESIS_VK_SOURCES ${src})
    elseif(src MATCHES "/rhi/webgpu/")
        list(APPEND GENESIS_WGPU_SOURCES ${src})
    else()
        list(APPEND GENESIS_COMMON_SOURCES ${src})
    endif()
endforeach()

set(GENESIS_ENGINE_ALL_SOURCES ${GENESIS_COMMON_SOURCES})
if(GENESIS_BACKEND_OPENGL)
    list(APPEND GENESIS_ENGINE_ALL_SOURCES ${GENESIS_GL_SOURCES})
endif()
if(GENESIS_BACKEND_VULKAN)
    list(APPEND GENESIS_ENGINE_ALL_SOURCES ${GENESIS_VK_SOURCES})
    if(ANDROID)
        # API 28 lacks core 1.3 maintenance4 entry points. Keep VMA's ABI
        # consistent across every file, capped at the engine's 1.2 ceiling.
        set_property(SOURCE ${GENESIS_VK_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS VMA_VULKAN_VERSION=1002000)
    endif()
endif()
if(GENESIS_BACKEND_WEBGPU)
    list(APPEND GENESIS_ENGINE_ALL_SOURCES ${GENESIS_WGPU_SOURCES})
endif()

# Metal backend is Objective-C++ (.mm) and only on macOS; it is not picked
# up by the *.cpp glob, so add it explicitly.
if(GENESIS_BACKEND_METAL)
    list(APPEND GENESIS_ENGINE_ALL_SOURCES
         ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/rhi/metal/metal_ray_query.mm
        ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/rhi/metal/metal_backend.mm)
endif()
if(GENESIS_PLATFORM_MACOS)
    list(APPEND GENESIS_ENGINE_ALL_SOURCES
         ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/vision/camera_capture_macos.mm
         ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/vision/vision_apple_backend.mm)
endif()

# Keep the glTF codecs in the same archive as the engine for mobile and Web.
# Draco only contains its glTF decoder subset. Meshoptimizer v1.0 is required
# for KHR_meshopt_compression (vertex stream v1 and the COLOR filter).
if(GENESIS_SKIP_DRACO)
    set_property(SOURCE src/genesis/resource/gltf_compression.cpp APPEND PROPERTY COMPILE_DEFINITIONS GENESIS_SKIP_DRACO=1)
else()
    file(GLOB_RECURSE GENESIS_DRACO_SOURCES CONFIGURE_DEPENDS ${GENESIS_EXTERNAL_DIR}/draco/*.cc)
    list(APPEND GENESIS_ENGINE_ALL_SOURCES ${GENESIS_DRACO_SOURCES})
endif()
if(GENESIS_SKIP_MESHOPT)
    set_property(SOURCE src/genesis/resource/gltf_compression.cpp APPEND PROPERTY COMPILE_DEFINITIONS GENESIS_SKIP_MESHOPT=1)
else()
    list(APPEND GENESIS_ENGINE_ALL_SOURCES
        ${GENESIS_EXTERNAL_DIR}/meshoptimizer/indexcodec.cpp
        ${GENESIS_EXTERNAL_DIR}/meshoptimizer/vertexcodec.cpp
        ${GENESIS_EXTERNAL_DIR}/meshoptimizer/vertexfilter.cpp)
endif()
if(GENESIS_SKIP_KTX2)
    set_property(SOURCE src/genesis/resource/ktx2.cpp APPEND PROPERTY COMPILE_DEFINITIONS GENESIS_SKIP_KTX2=1)
else()
    # KTX2 runtime only. No encoder, network fetch or host-specific codec dependency.
    set(GENESIS_KTX_SOURCES
        ${GENESIS_EXTERNAL_DIR}/basisu/transcoder/basisu_transcoder.cpp
        ${GENESIS_EXTERNAL_DIR}/basisu/zstd/zstddeclib.c
        ${GENESIS_EXTERNAL_DIR}/detex/clamp.c
        ${GENESIS_EXTERNAL_DIR}/detex/decompress-etc.c
        ${GENESIS_EXTERNAL_DIR}/detex/decompress-eac.c)
    list(APPEND GENESIS_ENGINE_ALL_SOURCES ${GENESIS_KTX_SOURCES})
    set_source_files_properties(${GENESIS_KTX_SOURCES} PROPERTIES COMPILE_FLAGS "-w")
    set_property(SOURCE ${GENESIS_EXTERNAL_DIR}/basisu/transcoder/basisu_transcoder.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        BASISD_SUPPORT_DXT1=0 BASISD_SUPPORT_DXT5A=0 BASISD_SUPPORT_BC7=0
        BASISD_SUPPORT_ATC=0 BASISD_SUPPORT_PVRTC1=0 BASISD_SUPPORT_PVRTC2=0
        BASISD_SUPPORT_FXT1=0 BASISD_SUPPORT_ETC2_EAC_RG11=0
        BASISD_SUPPORT_ASTC_HIGHER_OPAQUE_QUALITY=1 BASISD_USE_UNALIGNED_WORD_READS=0)
endif()
add_subdirectory(src/external/JoltPhysics)
add_library(GenesisEngine STATIC ${GENESIS_ENGINE_ALL_SOURCES} ${IMGUI_SOURCES} ${LUA_SOURCES} ${GENESIS_TRACY_SOURCES})

# Compile the native Vulkan RT provider. The logical device negotiates AS,
# inline query and TraceRays at runtime before initializing this provider.
if(GENESIS_BACKEND_VULKAN)
    set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/rhi/vulkan/vk_raytracing.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS GENESIS_VULKAN_RT_DEVICE_ENABLED=1)
endif()

# The Metal backend is Objective-C++ with ARC: every Metal object lives in a
# strong id<> member of a C++ class defined inside metal_backend.mm, so the
# rest of the engine never sees Objective-C.
if(GENESIS_BACKEND_METAL)
    set_source_files_properties(
        ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/rhi/metal/metal_ray_query.mm
        ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/rhi/metal/metal_backend.mm
        PROPERTIES COMPILE_FLAGS "-x objective-c++ -fobjc-arc")
endif()
if(GENESIS_PLATFORM_MACOS)
    set_source_files_properties(
        ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/vision/camera_capture_macos.mm
        ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/vision/vision_apple_backend.mm
        PROPERTIES COMPILE_FLAGS "-x objective-c++ -fobjc-arc")
endif()

# GL 4.1 uses typed buffer views and fragment invocations of the common BVH kernels.
set(hybrid_shader_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/genesis/renderer/shaders/hybrid")
foreach(part checker instances lighting rayquery_fragment rayquery_body denoise_fragment denoise_body)
    set(shader_file "${hybrid_shader_dir}/${part}.glsl")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${shader_file}")
    file(READ "${shader_file}" ${part})
endforeach()
configure_file("${hybrid_shader_dir}/hybrid_fragment_shaders.hpp.in"
               "${CMAKE_CURRENT_BINARY_DIR}/hybrid_fragment_shaders.hpp" @ONLY)
target_link_libraries(GenesisEngine PRIVATE Jolt::Jolt)
target_include_directories(GenesisEngine PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_include_directories(GenesisEngine PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis
    ${CMAKE_CURRENT_SOURCE_DIR}/src/external
    ${CMAKE_CURRENT_SOURCE_DIR}/src/external/imgui
    ${CMAKE_CURRENT_SOURCE_DIR}/src/external/lua
    ${CMAKE_CURRENT_SOURCE_DIR}/src/external/minimp3
    ${CMAKE_BINARY_DIR}/generated
)

if(GENESIS_ENABLE_TRACY)
    # PUBLIC so demo/tests and backend TUs see the same TRACY_ENABLE / layout.
    target_include_directories(GenesisEngine PUBLIC ${GENESIS_TRACY_DIR})
    target_compile_definitions(GenesisEngine PUBLIC
        GENESIS_ENABLE_TRACY=1 TRACY_ENABLE TRACY_ON_DEMAND)
    if(UNIX AND NOT APPLE)
        target_link_libraries(GenesisEngine PUBLIC ${CMAKE_DL_LIBS} Threads::Threads)
    endif()
endif()

if(GENESIS_FFMPEG_FOUND)
    target_include_directories(GenesisEngine PUBLIC ${GENESIS_FFMPEG_INCLUDE_DIR})
    target_link_libraries(GenesisEngine PUBLIC ${_ffmpeg_libs})
    target_compile_definitions(GenesisEngine PUBLIC GENESIS_ENABLE_FFMPEG=1)
    list(GET _ffmpeg_libs 0 _genesis_ffmpeg_first_lib)
    get_filename_component(_genesis_ffmpeg_libdir "${_genesis_ffmpeg_first_lib}" DIRECTORY)
    target_link_options(GenesisEngine PUBLIC "-Wl,-rpath,${_genesis_ffmpeg_libdir}")
else()
    target_compile_definitions(GenesisEngine PUBLIC GENESIS_ENABLE_FFMPEG=0)
endif()

if(GENESIS_ENABLE_JS)
    target_include_directories(GenesisEngine PUBLIC ${GENESIS_V8_INCLUDE_DIR})
    target_link_libraries(GenesisEngine PUBLIC ${GENESIS_V8_LIBRARY})
    target_compile_definitions(GenesisEngine PUBLIC GENESIS_ENABLE_V8=1)
    # libnode needs its private ICU / c-ares / libuv next to it at run time.
    get_filename_component(_genesis_v8_libdir "${GENESIS_V8_LIBRARY}" DIRECTORY)
    if(UNIX AND NOT APPLE)
        # DT_RPATH (not RUNPATH) is transitive, so libnode's own dependencies
        # (ICU, c-ares, libuv) are found next to it.
        target_link_options(GenesisEngine PUBLIC "-Wl,-rpath,${_genesis_v8_libdir}" "-Wl,--disable-new-dtags")
    else()
        target_link_options(GenesisEngine PUBLIC "-Wl,-rpath,${_genesis_v8_libdir}")
    endif()
    if(GENESIS_V8_ROOT)
        set(CMAKE_BUILD_RPATH "${_genesis_v8_libdir}" "${GENESIS_V8_ROOT}/lib")
        set(CMAKE_INSTALL_RPATH "${_genesis_v8_libdir}" "${GENESIS_V8_ROOT}/lib")
    endif()
else()
    target_compile_definitions(GenesisEngine PUBLIC GENESIS_ENABLE_V8=0)
endif()

target_compile_definitions(GenesisEngine PUBLIC
    GENESIS_RHI_OPENGL=$<BOOL:${GENESIS_BACKEND_OPENGL}>
    GENESIS_RHI_VULKAN=$<BOOL:${GENESIS_BACKEND_VULKAN}>
    GENESIS_RHI_METAL=$<BOOL:${GENESIS_BACKEND_METAL}>
    GENESIS_RHI_WEBGPU=$<BOOL:${GENESIS_BACKEND_WEBGPU}>
    GENESIS_PLATFORM_MACOS=$<BOOL:${GENESIS_PLATFORM_MACOS}>
    GENESIS_PLATFORM_LINUX=$<BOOL:${GENESIS_PLATFORM_LINUX}>
    GENESIS_ENGINE_VERSION="${PROJECT_VERSION}"
)

target_compile_definitions(GenesisEngine PRIVATE
    _CRT_SECURE_NO_WARNINGS
)
if(GENESIS_PLATFORM_LINUX AND NOT EMSCRIPTEN)
    target_compile_definitions(GenesisEngine PRIVATE LUA_USE_LINUX)
elseif(GENESIS_PLATFORM_MACOS)
    target_compile_definitions(GenesisEngine PRIVATE LUA_USE_MACOSX GL_SILENCE_DEPRECATION ACCELERATE_NEW_LAPACK)
endif()

# Dawn-native vendor macro (Emscripten defines __EMSCRIPTEN__ itself; wgpu-native
# is the platform header default when neither is set).
if(GENESIS_WGPU_VENDOR STREQUAL "dawn")
    target_compile_definitions(GenesisEngine PUBLIC GS_WGPU_DAWN=1 GENESIS_WEBGPU_DAWN=1)
endif()

target_link_libraries(GenesisEngine PUBLIC
    ${GENESIS_SDL_TARGET}
    GenesisShaderHeaders
)
if(NOT EMSCRIPTEN)
    target_link_libraries(GenesisEngine PUBLIC Threads::Threads ZLIB::ZLIB)
    if(CURL_FOUND)
        if(TARGET CURL::libcurl)
            target_link_libraries(GenesisEngine PUBLIC CURL::libcurl)
        else()
            target_include_directories(GenesisEngine PUBLIC ${CURL_INCLUDE_DIRS})
            target_link_libraries(GenesisEngine PUBLIC ${CURL_LIBRARIES})
        endif()
        target_compile_definitions(GenesisEngine PUBLIC GENESIS_ENABLE_CURL=1)
        message(STATUS "libcurl found: AI remote LLM HTTP client enabled")
    else()
        target_compile_definitions(GenesisEngine PUBLIC GENESIS_ENABLE_CURL=0)
    endif()
else()
    target_compile_definitions(GenesisEngine PUBLIC GENESIS_ENABLE_CURL=0)
endif()

if(GENESIS_BACKEND_VULKAN)
    target_include_directories(GenesisEngine PUBLIC ${Vulkan_INCLUDE_DIRS})
    target_link_libraries(GenesisEngine PUBLIC ${Vulkan_LIBRARIES})
endif()

if(GENESIS_BACKEND_WEBGPU AND EMSCRIPTEN)
    # WebGPU headers + JS bridge and SDL/zlib ports all arrive through the
    # GenesisEmPorts interface (linked as GENESIS_SDL_TARGET above).
    target_compile_definitions(GenesisEngine PUBLIC GENESIS_WGPU_EMSCRIPTEN=1)
elseif(GENESIS_BACKEND_WEBGPU AND GENESIS_WGPU_VENDOR STREQUAL "dawn")
    target_include_directories(GenesisEngine PUBLIC ${GENESIS_DAWN_INCLUDE_DIRS})
    target_link_libraries(GenesisEngine PUBLIC ${GENESIS_DAWN_LIBRARIES})
elseif(GENESIS_BACKEND_WEBGPU)
    target_include_directories(GenesisEngine PUBLIC ${GENESIS_WGPU_INCLUDE_DIR})
    target_link_libraries(GenesisEngine PUBLIC ${GENESIS_WGPU_LIBRARY})
    get_filename_component(_wgpu_libdir "${GENESIS_WGPU_LIBRARY}" DIRECTORY)
    if(UNIX AND NOT APPLE)
        target_link_options(GenesisEngine PUBLIC "-Wl,-rpath,${_wgpu_libdir}")
        # wgpu-native links dl/pthread; make sure they are present.
        target_link_libraries(GenesisEngine PUBLIC ${CMAKE_DL_LIBS} Threads::Threads)
    elseif(APPLE)
        target_link_options(GenesisEngine PUBLIC "-Wl,-rpath,${_wgpu_libdir}")
    endif()
endif()

if(GENESIS_PLATFORM_MACOS)
    set(GENESIS_MACOS_FRAMEWORKS
        "-framework Cocoa"
        "-framework QuartzCore"
        "-framework IOKit"
        "-framework CoreVideo"
        "-framework CoreMedia"
        "-framework CoreGraphics"
        "-framework CoreFoundation"
        "-framework AVFoundation"
        "-framework Vision"
        "-framework Accelerate")
    if(GENESIS_BACKEND_OPENGL)
        list(APPEND GENESIS_MACOS_FRAMEWORKS "-framework OpenGL")
    endif()
    if(GENESIS_BACKEND_METAL OR GENESIS_BACKEND_WEBGPU)
        list(APPEND GENESIS_MACOS_FRAMEWORKS "-framework Metal")
    endif()
    target_link_libraries(GenesisEngine PUBLIC ${GENESIS_MACOS_FRAMEWORKS})
elseif(NOT EMSCRIPTEN)
    target_link_libraries(GenesisEngine PUBLIC ${CMAKE_DL_LIBS})
    if(GENESIS_BACKEND_OPENGL)
        find_library(GENESIS_GL_LIBRARY NAMES GL)
        if(GENESIS_GL_LIBRARY)
            target_link_libraries(GenesisEngine PUBLIC ${GENESIS_GL_LIBRARY})
        else()
            message(WARNING "libGL not found; the OpenGL backend may fail to link")
        endif()
    endif()
else()
    # Emscripten: no host libdl/libGL; SDL/zlib/WebGPU come from ports and the
    # browser provides the graphics API.
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(GenesisEngine PRIVATE -Wno-unused-parameter -Wno-missing-field-initializers)
endif()

# Vendored third party code is compiled without our warning settings
set_source_files_properties(${IMGUI_SOURCES} ${LUA_SOURCES} PROPERTIES COMPILE_FLAGS "-w")

# ---------------------------------------------------------------------------
# Demo
# ---------------------------------------------------------------------------
if(IOS OR ANDROID)
    add_subdirectory(mobile)
    if(GENESIS_ANDROID_AAR)
        set_property(SOURCE mobile/mobile_boot.cpp APPEND PROPERTY COMPILE_DEFINITIONS GENESIS_ANDROID_AAR=1)
    endif()
    if(GENESIS_MOBILE_PROFILE)
        set_property(SOURCE src/genesis/resource/ktx2.cpp APPEND PROPERTY COMPILE_DEFINITIONS GENESIS_MOBILE_PROFILE=1)
    endif()
endif()

if(GENESIS_BUILD_DEMO)
    file(GLOB GENESIS_DEMO_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/demo/*.cpp)
    if(GENESIS_DEMO_SOURCES)
        add_executable(GenesisDemo ${GENESIS_DEMO_SOURCES})
        target_link_libraries(GenesisDemo PRIVATE GenesisEngine)
        target_include_directories(GenesisDemo PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis)
        target_compile_definitions(GenesisDemo PRIVATE
            GENESIS_ASSET_DIR="${GENESIS_ASSET_DIR}"
            GENESIS_VULKAN_VALIDATION_DEFAULT=$<BOOL:${GENESIS_VULKAN_VALIDATION}>)
        set_target_properties(GenesisDemo PROPERTIES OUTPUT_NAME "genesis_demo")

        if(GENESIS_PLATFORM_MACOS AND NOT EMSCRIPTEN)
            set(GENESIS_MACOS_BUNDLE_ID "com.genesis.render.demo" CACHE STRING "macOS bundle identifier")
            set(GENESIS_MACOS_EXECUTABLE "genesis_demo")
            set(GENESIS_MACOS_NAME "Genesis Render")
            set(_genesis_plist "${CMAKE_CURRENT_BINARY_DIR}/Info.plist")
            configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/macos/Info.plist.in" "${_genesis_plist}" @ONLY)
            target_link_options(GenesisDemo PRIVATE
                "-Wl,-sectcreate,__TEXT,__info_plist,${_genesis_plist}")
            set_property(TARGET GenesisDemo APPEND PROPERTY LINK_DEPENDS "${_genesis_plist}")

            set(_genesis_app_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Genesis Render.app")
            add_custom_command(TARGET GenesisDemo POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "${_genesis_app_dir}/Contents/MacOS"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_genesis_plist}" "${_genesis_app_dir}/Contents/Info.plist"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:GenesisDemo>" "${_genesis_app_dir}/Contents/MacOS/genesis_demo"
                COMMAND ${CMAKE_COMMAND} -DGENESIS_APP_DIR="${_genesis_app_dir}"
                        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/macos/sign_app.cmake"
                COMMENT "Packaging macOS camera-ready app bundle: Genesis Render.app"
                VERBATIM)
        endif()

        if(EMSCRIPTEN)
            # Emit genesis_demo.html (+ .js/.wasm and the preloaded .data).
            set_target_properties(GenesisDemo PROPERTIES SUFFIX ".html")

            set_property(TARGET GenesisDemo APPEND PROPERTY LINK_DEPENDS
                "${CMAKE_CURRENT_SOURCE_DIR}/web/shell.html"
                "${GENESIS_WEB_STAGE}/assets/packages/flappy_bird.gpkg"
                "${GENESIS_WEB_STAGE}/assets/packages/gomoku.gpkg")
            set(_gen_web_link_opts
                "-sALLOW_MEMORY_GROWTH=1"
                "-sINITIAL_MEMORY=128MB"
                "-sSTACK_SIZE=5MB"
                "-sFORCE_FILESYSTEM=1"
                "-sFETCH=1"
                "-sEXIT_RUNTIME=0"
                # Asyncify lets the RHI yield to the browser event loop while
                # waiting for adapter/device/pop-scope/map callbacks (no busy
                # wait).  Single-threaded: no SharedArrayBuffer / COOP/COEP.
                "-sASYNCIFY=1"
                "-sASYNCIFY_STACK_SIZE=1048576"
                "--shell-file" "${CMAKE_CURRENT_SOURCE_DIR}/web/shell.html"
            )

            # Pack the staged asset tree into MEMFS at /assets.  Run
            # scripts/web_stage_assets.sh (or scripts/build_web.sh) first.
            if(IS_DIRECTORY "${GENESIS_WEB_STAGE}/assets")
                list(APPEND _gen_web_link_opts
                    "--preload-file" "${GENESIS_WEB_STAGE}/assets@/assets")
                message(STATUS "Web assets: preloading ${GENESIS_WEB_STAGE}/assets @ /assets")
            else()
                message(WARNING "Web asset stage not found at ${GENESIS_WEB_STAGE}/assets; "
                                "linking WITHOUT --preload-file. Run scripts/web_stage_assets.sh "
                                "then reconfigure to embed assets.")
            endif()

            target_link_options(GenesisDemo PRIVATE ${_gen_web_link_opts})
        endif()
    endif()

    # Generic zero-recompile WebGPU .gpkg browser player (`genesis_web_player.html/.js/.wasm/.data`).
    if(EMSCRIPTEN AND GENESIS_BUILD_TOOLS)
        add_executable(GenesisWebPlayer
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/genesis_player.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/demo/flappy_bird.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/demo/gomoku.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/demo/builtin_game_runtime.cpp)
        target_link_libraries(GenesisWebPlayer PRIVATE GenesisEngine)
        target_include_directories(GenesisWebPlayer PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis
            ${CMAKE_CURRENT_SOURCE_DIR}/demo)
        target_compile_definitions(GenesisWebPlayer PRIVATE
            GENESIS_ASSET_DIR="/assets")
        set_target_properties(GenesisWebPlayer PROPERTIES
            OUTPUT_NAME "genesis_web_player"
            SUFFIX ".html")
        set_property(TARGET GenesisWebPlayer APPEND PROPERTY LINK_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/web/player_shell.html")
        set(_gen_web_player_opts
            "-sALLOW_MEMORY_GROWTH=1"
            "-sINITIAL_MEMORY=128MB"
            "-sSTACK_SIZE=5MB"
            "-sFORCE_FILESYSTEM=1"
            "-sFETCH=1"
            "-sEXIT_RUNTIME=0"
            "-sASYNCIFY=1"
            "-sASYNCIFY_STACK_SIZE=1048576"
            "-sEXPORTED_FUNCTIONS=['_main','_genesis_web_load_package']"
            "-lidbfs.js"
            "-sEXPORTED_RUNTIME_METHODS=['FS','IDBFS','ccall','UTF8ToString','addRunDependency','removeRunDependency']"
            "--shell-file" "${CMAKE_CURRENT_SOURCE_DIR}/web/player_shell.html"
        )
        set(GENESIS_WEB_PLAYER_STAGE "${CMAKE_BINARY_DIR}/web-player-stage" CACHE PATH
            "Minimal assets/ stage (fonts + audio bus layout) for GenesisWebPlayer")
        if(IS_DIRECTORY "${GENESIS_WEB_PLAYER_STAGE}/assets")
            list(APPEND _gen_web_player_opts
                "--preload-file" "${GENESIS_WEB_PLAYER_STAGE}/assets@/assets")
            message(STATUS "Web Player assets: preloading ${GENESIS_WEB_PLAYER_STAGE}/assets @ /assets")
        elseif(IS_DIRECTORY "${GENESIS_WEB_STAGE}/assets")
            list(APPEND _gen_web_player_opts
                "--preload-file" "${GENESIS_WEB_STAGE}/assets@/assets")
        endif()
        target_link_options(GenesisWebPlayer PRIVATE ${_gen_web_player_opts})
    endif()
endif()

# ---------------------------------------------------------------------------
# Standalone Godot 4 Style Editor (`editor/` — strictly decoupled from `src/genesis/`)
# ---------------------------------------------------------------------------
function(genesis_camera_usage target suffix label)
    if(GENESIS_PLATFORM_MACOS AND NOT EMSCRIPTEN)
        set(GENESIS_MACOS_BUNDLE_ID "com.genesis.render.${suffix}")
        get_target_property(GENESIS_MACOS_EXECUTABLE ${target} OUTPUT_NAME)
        set(GENESIS_MACOS_NAME "${label}")
        set(plist "${CMAKE_CURRENT_BINARY_DIR}/${target}-Info.plist")
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/macos/Info.plist.in" "${plist}" @ONLY)
        target_link_options(${target} PRIVATE "-Wl,-sectcreate,__TEXT,__info_plist,${plist}")
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${plist}")
    endif()
endfunction()

if(GENESIS_BUILD_EDITOR AND NOT EMSCRIPTEN)
    file(GLOB GENESIS_EDITOR_CORE_SOURCES CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/editor/core/*.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/editor/bridge/*.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/editor/ui/*.cpp)

    add_library(GenesisEditorCore STATIC ${GENESIS_EDITOR_CORE_SOURCES})
    target_link_libraries(GenesisEditorCore PUBLIC GenesisEngine)
    # Compile the same Lua sources used by genesis_cli init into the editor.
    # Creating a game must not depend on a Python installation or the current directory.
    set(_studio_dir "${CMAKE_CURRENT_SOURCE_DIR}/tools/game_templates")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_studio_dir}/catalog.json")
    file(READ "${_studio_dir}/catalog.json" _studio_catalog)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/studio_catalog.inc"
         CONTENT "R\"GENESIS_CATALOG(${_studio_catalog})GENESIS_CATALOG\"")
    file(GLOB _studio_scripts RELATIVE "${_studio_dir}" CONFIGURE_DEPENDS
        "${_studio_dir}/*.lua" "${_studio_dir}/lib/*.lua")
    set(_studio_sources "")
    foreach(_script IN LISTS _studio_scripts)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_studio_dir}/${_script}")
        file(READ "${_studio_dir}/${_script}" _lua)
        string(APPEND _studio_sources "{\"${_script}\", R\"GENESIS_LUA(${_lua})GENESIS_LUA\"},\n")
    endforeach()
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/studio_templates.inc" CONTENT "${_studio_sources}")
    target_include_directories(GenesisEditorCore PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_include_directories(GenesisEditorCore PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis)
    target_compile_definitions(GenesisEditorCore PUBLIC
        GENESIS_ASSET_DIR="${GENESIS_ASSET_DIR}")
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(NOT Python3_Interpreter_FOUND)
        set(Python3_EXECUTABLE "python3")
    endif()
    target_compile_definitions(GenesisEditorCore PRIVATE
        GENESIS_STUDIO_WORKER="${CMAKE_CURRENT_SOURCE_DIR}/tools/studio_agent.py"
        GENESIS_STUDIO_PYTHON="${Python3_EXECUTABLE}"
        GENESIS_STUDIO_PLAYER="${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/genesis_player${CMAKE_EXECUTABLE_SUFFIX}")

    add_executable(GenesisEditor ${CMAKE_CURRENT_SOURCE_DIR}/editor/main.cpp)
    target_link_libraries(GenesisEditor PRIVATE GenesisEditorCore)
    set_target_properties(GenesisEditor PROPERTIES OUTPUT_NAME "genesis_editor")
    genesis_camera_usage(GenesisEditor editor "Genesis Editor")

    if(GENESIS_BUILD_TESTS)
        add_executable(GenesisEditorTests
            ${CMAKE_CURRENT_SOURCE_DIR}/editor/tests/test_editor_core_and_package.cpp)
        target_link_libraries(GenesisEditorTests PRIVATE GenesisEditorCore)
        set_target_properties(GenesisEditorTests PROPERTIES OUTPUT_NAME "genesis_editor_tests")
        enable_testing()
        add_test(NAME genesis_editor_tests COMMAND $<TARGET_FILE:GenesisEditorTests>)
        add_executable(GenesisMaterialGraphTests editor/tests/test_material_graph.cpp)
        target_link_libraries(GenesisMaterialGraphTests PRIVATE GenesisEditorCore)
        set_target_properties(GenesisMaterialGraphTests PROPERTIES OUTPUT_NAME "genesis_material_graph_tests")
        add_test(NAME genesis_material_graph_tests COMMAND $<TARGET_FILE:GenesisMaterialGraphTests>)
        add_executable(GenesisStudioTests editor/tests/test_game_studio.cpp)
        target_link_libraries(GenesisStudioTests PRIVATE GenesisEditorCore)
        set_target_properties(GenesisStudioTests PROPERTIES OUTPUT_NAME "genesis_studio_tests")
        add_test(NAME genesis_studio_tests COMMAND $<TARGET_FILE:GenesisStudioTests>)
        add_executable(GenesisGameLibraryTests editor/tests/test_game_library.cpp)
        target_link_libraries(GenesisGameLibraryTests PRIVATE GenesisEditorCore)
        set_target_properties(GenesisGameLibraryTests PROPERTIES OUTPUT_NAME "genesis_game_library_tests")
        add_test(NAME genesis_game_library_tests COMMAND $<TARGET_FILE:GenesisGameLibraryTests>)
        if(GENESIS_BUILD_TOOLS AND Python3_Interpreter_FOUND)
            add_test(NAME genesis_regression_tests
                     COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_genesis_regression.py")
            set_tests_properties(genesis_regression_tests PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME genesis_reference_tests
                     COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_genesis_reference.py")
            set_tests_properties(genesis_reference_tests PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME genesis_web_export_tests
                     COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_web_export.py")
            add_test(NAME genesis_mobile_export_tests
                     COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_mobile_export.py")
            set_tests_properties(genesis_mobile_export_tests PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME genesis_mobile_video_tests
                     COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_mobile_video.py")
            add_test(NAME genesis_mobile_formats_tests
                     COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_mobile_formats.py")
            set_tests_properties(genesis_mobile_formats_tests PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME genesis_mobile_release_tests
                     COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_mobile_release.py")
            add_test(NAME genesis_mobile_profile_tests
                     COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_mobile_profile.py")
            add_executable(GenesisAgentTests editor/tests/test_studio_agent.cpp)
            target_link_libraries(GenesisAgentTests PRIVATE GenesisEditorCore)
            set_target_properties(GenesisAgentTests PROPERTIES OUTPUT_NAME "genesis_agent_tests")
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Offline hybrid BVH/asset baking tool
# ---------------------------------------------------------------------------
if(GENESIS_BUILD_TOOLS AND NOT EMSCRIPTEN)
    add_executable(GenesisHybridBake ${CMAKE_CURRENT_SOURCE_DIR}/tools/hybrid_bake.cpp)
    target_link_libraries(GenesisHybridBake PRIVATE GenesisEngine)
    target_include_directories(GenesisHybridBake PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis)
    set_target_properties(GenesisHybridBake PROPERTIES OUTPUT_NAME "genesis_hybrid_bake")

    add_executable(GenesisPlayer
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/genesis_player.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/demo/flappy_bird.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/demo/gomoku.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/demo/builtin_game_runtime.cpp)
    target_link_libraries(GenesisPlayer PRIVATE GenesisEngine)
    target_include_directories(GenesisPlayer PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis
        ${CMAKE_CURRENT_SOURCE_DIR}/demo)
    target_compile_definitions(GenesisPlayer PRIVATE
        GENESIS_ASSET_DIR="${GENESIS_ASSET_DIR}")
    set_target_properties(GenesisPlayer PROPERTIES OUTPUT_NAME "genesis_player")
    genesis_camera_usage(GenesisPlayer player "Genesis Player")
    if(TARGET GenesisEditor)
        add_dependencies(GenesisEditor GenesisPlayer)
    endif()
    if(TARGET GenesisAgentTests)
        add_dependencies(GenesisAgentTests GenesisPlayer)
    endif()
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(GENESIS_BUILD_TESTS)
    file(GLOB GENESIS_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp)
    if(GENESIS_TEST_SOURCES)
        if(APPLE AND GENESIS_BACKEND_METAL)
            add_executable(GenesisGaussianBenchmark EXCLUDE_FROM_ALL tools/benchmark_gaussian.cpp)
            target_link_libraries(GenesisGaussianBenchmark PRIVATE GenesisEngine)
            set_target_properties(GenesisGaussianBenchmark PROPERTIES OUTPUT_NAME "genesis_gaussian_benchmark")
        endif()
        add_executable(GenesisTests ${GENESIS_TEST_SOURCES})
        target_sources(GenesisTests PRIVATE demo/model_viewer.cpp demo/flappy_bird.cpp demo/gomoku.cpp demo/builtin_game_runtime.cpp)
        target_link_libraries(GenesisTests PRIVATE GenesisEngine)
        target_include_directories(GenesisTests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/src/genesis
            ${CMAKE_CURRENT_SOURCE_DIR}/demo)
        target_compile_definitions(GenesisTests PRIVATE
            GENESIS_ASSET_DIR="${GENESIS_ASSET_DIR}"
            GENESIS_VULKAN_VALIDATION_DEFAULT=$<BOOL:${GENESIS_VULKAN_VALIDATION}>)
        set_target_properties(GenesisTests PROPERTIES OUTPUT_NAME "genesis_tests")
        enable_testing()
        add_test(NAME genesis_unit_tests COMMAND $<TARGET_FILE:GenesisTests> --no-window)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(NAME game_package_validation
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_game_packages.py)
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Legacy macOS camera demo (original v1 code, kept for reference)
# ---------------------------------------------------------------------------
if(GENESIS_LEGACY_DEMO1)
    if(GENESIS_PLATFORM_MACOS)
        add_subdirectory(src/demo1)
    else()
        message(STATUS "GENESIS_LEGACY_DEMO1 requires macOS (AVFoundation) - skipped")
    endif()
endif()

message(STATUS "----------------------------------------------------------")
message(STATUS " Configure complete. Build with:")
message(STATUS "   cmake --build ${CMAKE_BINARY_DIR} -j")
message(STATUS "----------------------------------------------------------")
