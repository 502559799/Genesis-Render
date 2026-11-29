# ============================================================================
# FindDawn.cmake - Locate a Google Dawn native build/install for Genesis.
#
# Consumed when -DGENESIS_WEBGPU_DAWN=ON.  Provide either:
#   * GENESIS_DAWN_ROOT pointing at a CMake install prefix produced by
#     `cmake --install <dawn-build> --prefix <dir>` (DAWN_ENABLE_INSTALL=ON),
#   * or a Dawn build tree / source tree (headers under include/ or
#     out/gen/include, libraries anywhere under the root),
#   * or the DAWN_ROOT environment variable.
#
# Sets:
#   Dawn_FOUND
#   GENESIS_DAWN_INCLUDE_DIRS
#   GENESIS_DAWN_LIBRARIES
# and, when a package config is available, the imported `dawn::webgpu_dawn`
# target is reused (appended to GENESIS_DAWN_LIBRARIES by target name).
# ============================================================================

# 1) Prefer an installed CMake package if the root contains one.
set(_dawn_config_hints
    "${GENESIS_DAWN_ROOT}"
    "$ENV{DAWN_ROOT}"
    "${GENESIS_DAWN_ROOT}/lib/cmake"
    "${GENESIS_DAWN_ROOT}/lib64/cmake"
    "${GENESIS_DAWN_ROOT}/out/Release"
    "${GENESIS_DAWN_ROOT}/out/Debug")

find_package(Dawn CONFIG QUIET HINTS ${_dawn_config_hints}
             PATH_SUFFIXES Dawn dawn lib/cmake/Dawn lib/cmake/dawn)

if(Dawn_FOUND OR TARGET dawn::webgpu_dawn OR TARGET webgpu_dawn)
    if(TARGET dawn::webgpu_dawn)
        set(GENESIS_DAWN_LIBRARIES dawn::webgpu_dawn)
    elseif(TARGET webgpu_dawn)
        set(GENESIS_DAWN_LIBRARIES webgpu_dawn)
    endif()
    # Header dirs are propagated by the imported target; also expose the root
    # include for any direct include checks/diagnostics.
    find_path(GENESIS_DAWN_INCLUDE_DIR NAMES webgpu/webgpu.h dawn/webgpu.h
              HINTS ${_dawn_config_hints} PATH_SUFFIXES include gen/include out/Release/gen/include)
    set(GENESIS_DAWN_INCLUDE_DIRS "${GENESIS_DAWN_INCLUDE_DIR}")
    include(FindPackageHandleStandardArgs)
    find_package_handle_standard_args(Dawn DEFAULT_MSG GENESIS_DAWN_LIBRARIES)
    return()
endif()

# 2) Manual search.
find_path(GENESIS_DAWN_INCLUDE_DIR
    NAMES webgpu/webgpu.h dawn/webgpu.h
    HINTS ${_dawn_config_hints}
    PATH_SUFFIXES
        include
        out/Release/gen/include
        out/Debug/gen/include
        out/gen/include
        gen/include)

# Modern Dawn consolidates the C API into webgpu_dawn; older trees split
# dawn_native / dawn_platform / dawn_proc.  Collect whatever exists.
set(_dawn_lib_names
    webgpu_dawn libwebgpu_dawn
    dawn_native libdawn_native
    dawn_proc libdawn_proc
    dawn_platform libdawn_platform)

set(GENESIS_DAWN_LIBRARIES "")
foreach(_lib ${_dawn_lib_names})
    find_library(_found_${_lib} NAMES ${_lib}
        HINTS ${_dawn_config_hints}
        PATH_SUFFIXES lib lib64 out/Release out/Debug out/Release/src/dawn/native
                      out/Release/src/dawn/platform out/Debug/src/dawn/native)
    if(_found_${_lib})
        list(APPEND GENESIS_DAWN_LIBRARIES "${_found_${_lib}}")
    endif()
endforeach()

# webgpu_dawn is the preferred single library; require at least the header and
# one Dawn library.  On some static builds the set is split, so do not require
# a specific name beyond "at least one".
include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(Dawn DEFAULT_MSG
    GENESIS_DAWN_INCLUDE_DIR GENESIS_DAWN_LIBRARIES)

if(Dawn_FOUND)
    set(GENESIS_DAWN_INCLUDE_DIRS "${GENESIS_DAWN_INCLUDE_DIR}")
    message(STATUS "FindDawn: includes=${GENESIS_DAWN_INCLUDE_DIRS} libs=${GENESIS_DAWN_LIBRARIES}")
    # Dawn native on Linux needs X11/dl/pthread; the engine already links dl and
    # threads on desktop.  X11 is pulled via SDL syswm surface creation only.
endif()
