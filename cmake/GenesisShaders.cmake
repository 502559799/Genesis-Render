# ============================================================================
#  Genesis Render - shader header generation
#
#  Generated GLSL/SPIR-V/MSL/WGSL registries are committed. AUTO regenerates
#  only when the complete toolchain is available, so a partial desktop
#  toolchain cannot replace committed Metal or WebGPU payloads with nullptr.
#  ON is strict for every enabled backend that consumes generated variants.
# ============================================================================

option(GENESIS_STRIP_UNUSED_SHADER_VARIANTS "Exclude shader payloads for disabled RHI backends" ON)

function(genesis_configure_shaders)
    set(GENESIS_SHADER_DIR ${CMAKE_SOURCE_DIR}/src/genesis/renderer/shaders)
    set(GENESIS_SHADER_GEN_DIR ${GENESIS_SHADER_DIR}/generated)

    # Keep the committed sources portable across build trees. Only the
    # registry translation unit needs to be recompiled when toggling this.
    if(GENESIS_STRIP_UNUSED_SHADER_VARIANTS)
        set_property(SOURCE "${GENESIS_SHADER_GEN_DIR}/genesis_shaders_generated.cpp"
                     APPEND PROPERTY COMPILE_DEFINITIONS GENESIS_STRIP_UNUSED_SHADER_VARIANTS=1)
    endif()

    add_library(GenesisShaderHeaders INTERFACE)
    target_include_directories(GenesisShaderHeaders INTERFACE
        ${GENESIS_SHADER_GEN_DIR}
        ${GENESIS_SHADER_DIR})

    find_package(Python3 COMPONENTS Interpreter QUIET)
    find_program(GLSLANG_VALIDATOR NAMES glslangValidator glslang glslc
                 HINTS ENV VULKAN_SDK PATH_SUFFIXES bin Bin)
    find_program(SPIRV_CROSS_EXECUTABLE NAMES spirv-cross
                 HINTS ENV VULKAN_SDK PATH_SUFFIXES bin Bin)

    # Match build_shaders.py's naga discovery, including explicit environment
    # overrides and the workspace toolchain layout.
    set(_naga_executable "")
    if(DEFINED ENV{NAGA} AND EXISTS "$ENV{NAGA}")
        set(_naga_executable "$ENV{NAGA}")
    elseif(DEFINED ENV{NAGA_BIN} AND EXISTS "$ENV{NAGA_BIN}")
        set(_naga_executable "$ENV{NAGA_BIN}")
    else()
        find_program(_naga_executable NAMES naga
                     HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/.cargo/bin"
                           "${CMAKE_SOURCE_DIR}/../deps/naga/bin"
                           "${CMAKE_SOURCE_DIR}/../../toolchain/cargo/bin"
                           "${CMAKE_SOURCE_DIR}/../toolchain/cargo/bin")
    endif()

    # WGSL also needs the native (not Emscripten) host compiler used to build
    # webgpu_spirv.cpp. An explicit environment value is validated by the script.
    set(_shader_host_cxx "")
    if(DEFINED ENV{GENESIS_HOST_CXX})
        set(_shader_host_cxx "$ENV{GENESIS_HOST_CXX}")
    elseif(DEFINED ENV{HOSTCXX})
        set(_shader_host_cxx "$ENV{HOSTCXX}")
    else()
        find_program(_shader_host_cxx NAMES g++ clang++ c++ cxx)
    endif()

    set(_need_wgsl OFF)
    if(GENESIS_BACKEND_WEBGPU)
        set(_need_wgsl ON)
    endif()

    set(_want_rebuild OFF)
    set(_strict_configure OFF)
    set(_require_msl OFF)
    set(_require_wgsl OFF)

    if(GENESIS_REBUILD_SHADERS STREQUAL "ON")
        set(_want_rebuild ON)
        set(_strict_configure ON)
        if(GENESIS_BACKEND_METAL)
            set(_require_msl ON)
        endif()
        if(_need_wgsl)
            set(_require_wgsl ON)
        endif()
    elseif(GENESIS_REBUILD_SHADERS STREQUAL "AUTO")
        # Every generated variant is committed, including variants for backends
        # not enabled in this particular build. Require all tools before AUTO
        # touches the registry; otherwise keep the known-good outputs intact.
        set(_auto_missing "")
        if(NOT Python3_FOUND)
            list(APPEND _auto_missing Python3)
        endif()
        if(NOT GLSLANG_VALIDATOR)
            list(APPEND _auto_missing glslangValidator/glslc)
        endif()
        if(NOT SPIRV_CROSS_EXECUTABLE)
            list(APPEND _auto_missing spirv-cross)
        endif()
        if(NOT _naga_executable)
            list(APPEND _auto_missing naga)
        endif()
        if(NOT _shader_host_cxx)
            list(APPEND _auto_missing native-host-C++-compiler)
        endif()
        if(_auto_missing)
            list(JOIN _auto_missing ", " _auto_missing_text)
            message(STATUS "Shaders: AUTO preserving committed outputs (missing: ${_auto_missing_text})")
        else()
            set(_want_rebuild ON)
            set(_require_msl ON)
            set(_require_wgsl ON)
        endif()
    elseif(NOT GENESIS_REBUILD_SHADERS STREQUAL "OFF")
        message(FATAL_ERROR "GENESIS_REBUILD_SHADERS must be AUTO, ON or OFF")
    endif()

    if(_want_rebuild)
        if(NOT Python3_FOUND)
            message(FATAL_ERROR "GENESIS_REBUILD_SHADERS requires Python3")
        endif()
        if(NOT GLSLANG_VALIDATOR)
            message(FATAL_ERROR "GENESIS_REBUILD_SHADERS requires glslangValidator or glslc (Vulkan SDK)")
        endif()
        if(_require_msl AND NOT SPIRV_CROSS_EXECUTABLE)
            message(FATAL_ERROR "GENESIS_REBUILD_SHADERS=ON with Metal requires spirv-cross")
        endif()
        if(_require_wgsl AND NOT _naga_executable)
            message(FATAL_ERROR "GENESIS_REBUILD_SHADERS=ON with WebGPU requires naga-cli")
        endif()
        if(_require_wgsl AND NOT _shader_host_cxx)
            message(FATAL_ERROR "GENESIS_REBUILD_SHADERS=ON with WebGPU requires a native host C++ compiler")
        endif()

        set(_shader_tool_args "")
        if(SPIRV_CROSS_EXECUTABLE)
            list(APPEND _shader_tool_args --spirv-cross ${SPIRV_CROSS_EXECUTABLE})
        endif()
        if(_naga_executable)
            list(APPEND _shader_tool_args --naga ${_naga_executable})
        endif()
        if(_shader_host_cxx)
            list(APPEND _shader_tool_args --host-cxx ${_shader_host_cxx})
        endif()
        if(_require_msl)
            list(APPEND _shader_tool_args --require-msl)
        endif()
        if(_require_wgsl)
            list(APPEND _shader_tool_args --require-wgsl)
        endif()

        message(STATUS "Shaders: regenerating with ${GLSLANG_VALIDATOR}")

        # Run once at configure time so the main source glob sees new files.
        # The Python generator stages all outputs before publishing them.
        execute_process(
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/build_shaders.py
                    --shader-dir ${GENESIS_SHADER_DIR}
                    --out-dir ${GENESIS_SHADER_GEN_DIR}
                    --glslang ${GLSLANG_VALIDATOR} ${_shader_tool_args}
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            RESULT_VARIABLE _shader_result
            OUTPUT_VARIABLE _shader_output
            ERROR_VARIABLE _shader_error)
        if(NOT _shader_result EQUAL 0)
            if(_strict_configure)
                message(FATAL_ERROR "Required shader generation failed; committed outputs were preserved:\n${_shader_output}\n${_shader_error}")
            else()
                message(WARNING "Shader generation failed; committed outputs were preserved:\n${_shader_output}\n${_shader_error}")
            endif()
        else()
            message(STATUS "${_shader_output}")
        endif()

        file(GLOB_RECURSE GENESIS_SHADER_SOURCES CONFIGURE_DEPENDS
             ${GENESIS_SHADER_DIR}/*.vert ${GENESIS_SHADER_DIR}/*.frag
             ${GENESIS_SHADER_DIR}/*.comp ${GENESIS_SHADER_DIR}/*.glsl ${GENESIS_SHADER_DIR}/*.h)
        add_custom_target(GenesisShaders ALL
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/build_shaders.py
                    --shader-dir ${GENESIS_SHADER_DIR}
                    --out-dir ${GENESIS_SHADER_GEN_DIR}
                    --glslang ${GLSLANG_VALIDATOR} ${_shader_tool_args}
            DEPENDS ${GENESIS_SHADER_SOURCES} ${CMAKE_SOURCE_DIR}/scripts/build_shaders.py
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            COMMENT "Regenerating staged shader headers (GLSL + SPIR-V + MSL + WGSL)"
            VERBATIM)
        if(SPIRV_CROSS_EXECUTABLE AND GLSLANG_VALIDATOR MATCHES "glslangValidator")
            add_custom_target(GenesisInlineQueryShaders
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/build_inline_query.py
                        ${GLSLANG_VALIDATOR} ${SPIRV_CROSS_EXECUTABLE}
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                VERBATIM)
            add_dependencies(GenesisShaders GenesisInlineQueryShaders)
        endif()
    else()
        message(STATUS "Shaders: using committed generated headers "
                       "(set -DGENESIS_REBUILD_SHADERS=ON to regenerate)")
        if(NOT EXISTS ${GENESIS_SHADER_GEN_DIR}/genesis_shaders_generated.cpp)
            message(WARNING "Generated shader sources are missing: run "
                            "python3 scripts/build_shaders.py")
        endif()
    endif()
endfunction()
