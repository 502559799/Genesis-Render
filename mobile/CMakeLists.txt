target_compile_definitions(GenesisEngine PUBLIC GENESIS_MOBILE=1)
set(GENESIS_MOBILE_PACKAGE "" CACHE FILEPATH "Genesis game package for native Player")
set(GENESIS_MOBILE_ID "org.genesis.player" CACHE STRING "Mobile application identifier")
set(GENESIS_MOBILE_QUALITY "adaptive" CACHE STRING "Scene resolution defaults for the mobile Player")
set(GENESIS_MOBILE_TIER "scene" CACHE STRING "Default effect budget for scenes without quality_tier")
if(NOT GENESIS_MOBILE_TIER MATCHES "^(scene|auto|low|medium|high)$")
    message(FATAL_ERROR "Unknown mobile effect tier: ${GENESIS_MOBILE_TIER}")
endif()
option(GENESIS_MOBILE_PROFILE "Log sampled Player CPU and GPU times" OFF)
if(NOT GENESIS_MOBILE_QUALITY MATCHES "^(scene|adaptive|quality|performance)$")
    message(FATAL_ERROR "Unknown mobile quality setting: ${GENESIS_MOBILE_QUALITY}")
endif()
if(NOT EXISTS "${GENESIS_MOBILE_PACKAGE}")
    message(FATAL_ERROR "Select a .gpkg with -DGENESIS_MOBILE_PACKAGE")
endif()
set(player_sources
    ../tools/genesis_player.cpp ../demo/flappy_bird.cpp ../demo/gomoku.cpp
    ../demo/builtin_game_runtime.cpp mobile_boot.cpp)
set(payload "${CMAKE_CURRENT_BINARY_DIR}/payload")
configure_file("${GENESIS_MOBILE_PACKAGE}" "${payload}/boot.gpkg" COPYONLY)
configure_file(../assets/fonts/DejaVuSans.ttf "${payload}/DejaVuSans.ttf" COPYONLY)
if(IOS)
    target_sources(GenesisEngine PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/safe_area_ios.mm"
        "${CMAKE_CURRENT_SOURCE_DIR}/thermal_ios.mm")
    target_link_libraries(GenesisEngine PUBLIC "-framework Metal" "-framework QuartzCore" "-framework Accelerate" "-framework UIKit")
    set(resources "${payload}/boot.gpkg" "${payload}/DejaVuSans.ttf")
    set_source_files_properties(${resources} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    add_executable(GenesisMobile MACOSX_BUNDLE ${player_sources} ${resources} scene_ios.mm)
    set_source_files_properties(scene_ios.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    set_target_properties(GenesisMobile PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
        MACOSX_BUNDLE_GUI_IDENTIFIER "${GENESIS_MOBILE_ID}"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${GENESIS_MOBILE_ID}"
        XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2")
    target_link_libraries(GenesisMobile PRIVATE SDL2::SDL2main)
else()
    target_sources(GenesisEngine PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/safe_area_android.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/thermal_android.cpp")
    add_library(GenesisMobile SHARED ${player_sources})
    set_target_properties(GenesisMobile PROPERTIES OUTPUT_NAME main)
    target_link_libraries(GenesisMobile PRIVATE android log)
endif()
target_link_libraries(GenesisMobile PRIVATE GenesisEngine)
target_compile_definitions(GenesisMobile PRIVATE GENESIS_MOBILE_QUALITY="${GENESIS_MOBILE_QUALITY}"
    GENESIS_MOBILE_TIER="${GENESIS_MOBILE_TIER}"
    GENESIS_MOBILE_PROFILE=$<BOOL:${GENESIS_MOBILE_PROFILE}>)
target_include_directories(GenesisMobile PRIVATE ../demo .)
