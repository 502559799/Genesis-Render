# Upstream JoltPhysics v5.3.0 (MIT), Jolt/ and LICENSE only.
# https://github.com/jrouwe/JoltPhysics/releases/tag/v5.3.0
# Use the library target directly, without the sample project's global flags.
set(PHYSICS_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(BUILD_SHARED_LIBS OFF)
# libc++ in newer Emscripten versions omits transitive type_traits.
if(EMSCRIPTEN)
    add_compile_options(-include type_traits)
endif()
include(Jolt/Jolt.cmake)
