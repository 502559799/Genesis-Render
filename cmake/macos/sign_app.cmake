# Ad-hoc sign the optional Genesis Render.app bundle.  Signing is not required
# for local development and must never make the build fail on machines with a
# modified codesign setup.
if(NOT DEFINED GENESIS_APP_DIR)
    message(FATAL_ERROR "GENESIS_APP_DIR is required")
endif()

execute_process(
    COMMAND codesign --force --sign - "${GENESIS_APP_DIR}"
    RESULT_VARIABLE genesis_codesign_result
    OUTPUT_QUIET
    ERROR_QUIET
)
if(NOT genesis_codesign_result EQUAL 0)
    message(STATUS "Genesis: ad-hoc app codesign skipped (result ${genesis_codesign_result})")
endif()
