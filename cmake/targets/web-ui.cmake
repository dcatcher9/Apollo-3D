# Run npm only when dependencies or Web UI sources have changed.
find_program(NPM npm REQUIRED)
set(web_npm "${NPM}")
if(WIN32)
    set(web_npm cmd /C "${NPM}")
endif()
set(web_flags)
if(NPM_OFFLINE)
    list(APPEND web_flags --offline)
endif()
set(web_dependencies "${CMAKE_SOURCE_DIR}/package.json")
if(EXISTS "${CMAKE_SOURCE_DIR}/package-lock.json")
    list(APPEND web_dependencies "${CMAKE_SOURCE_DIR}/package-lock.json")
endif()
set(web_installed "${CMAKE_SOURCE_DIR}/node_modules/.apollo-installed")
add_custom_command(OUTPUT "${web_installed}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMAND ${web_npm} install ${web_flags}
        COMMAND "${CMAKE_COMMAND}" -E touch "${web_installed}"
        DEPENDS ${web_dependencies}
        COMMENT "Installing Web UI dependencies"
        VERBATIM)

file(GLOB_RECURSE web_inputs CONFIGURE_DEPENDS "${SUNSHINE_SOURCE_ASSETS_DIR}/common/assets/*")
# Changes to the list itself matter when a file is deleted.
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/web-inputs.txt" CONTENT "@web_inputs@" @ONLY)
# Track generated filenames outside the directory Vite clears on every build.
set(web_manifest "${CMAKE_BINARY_DIR}/web-outputs.txt")
set(web_builder "${CMAKE_CURRENT_LIST_DIR}/web-build.cmake")
set(web_command "${CMAKE_COMMAND}" "-DNPM=${NPM}" "-DASSETS=${SUNSHINE_SOURCE_ASSETS_DIR}"
        "-DOUTPUT=${CMAKE_BINARY_DIR}" "-DMANIFEST=${web_manifest}")
add_custom_command(OUTPUT "${web_manifest}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMAND ${web_command} -P "${web_builder}"
        DEPENDS "${web_installed}" "${CMAKE_SOURCE_DIR}/vite.config.js" "${web_builder}"
                "${CMAKE_BINARY_DIR}/web-inputs.txt" ${web_inputs}
        COMMENT "Building the Web UI"
        VERBATIM)
# The cheap manifest check also catches deleted, content-hashed JS and CSS chunks.
add_custom_target(web-ui ALL
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMAND ${web_command} -DCHECK_ONLY=ON -P "${web_builder}"
        DEPENDS "${web_manifest}"
        VERBATIM)
