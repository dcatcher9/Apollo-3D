# windows specific packaging
install(TARGETS sunshine RUNTIME DESTINATION "." COMPONENT application)
install(FILES "${PROJECT_SOURCE_DIR}/NOTICE" DESTINATION "." COMPONENT application)
install(FILES
        "${SUNSHINE_GAME3D_BUILD_DIR}/package/SunshineSBS.addon64"
        "${SUNSHINE_GAME3D_BUILD_DIR}/package/SunshineSBS-LICENSES.txt"
        "${SUNSHINE_GAME3D_BUILD_DIR}/package/install.ps1"
        "${SUNSHINE_GAME3D_BUILD_DIR}/package/install-runtime.ps1"
        DESTINATION "tools/reshade" COMPONENT application)
if(SUNSHINE_TEXT_HOOK_FILES)
    install(FILES ${SUNSHINE_TEXT_HOOK_FILES} DESTINATION "tools/text-hook" COMPONENT application)
endif()

include("${CMAKE_CURRENT_LIST_DIR}/windows_tensorrt_archive.cmake")

# Hardening: include zlib1.dll (loaded via LoadLibrary() in openssl's libcrypto.a)
install(FILES "${ZLIB}" DESTINATION "." COMPONENT application)

# ViGEmBus installer
set(VIGEMBUS_INSTALLER "${CMAKE_BINARY_DIR}/vigembus_installer.exe")
file(DOWNLOAD
        "https://github.com/nefarius/ViGEmBus/releases/download/v1.21.442.0/ViGEmBus_1.21.442_x64_x86_arm64.exe"
        ${VIGEMBUS_INSTALLER}
        SHOW_PROGRESS
        EXPECTED_HASH SHA256=155c50f1eec07bdc28d2f61a3e3c2c6c132fee7328412de224695f89143316bc
        TIMEOUT 60
)
install(FILES ${VIGEMBUS_INSTALLER}
        DESTINATION "scripts"
        RENAME "vigembus_installer.exe"
        COMPONENT gamepad)

# Adding tools
install(TARGETS dxgi-info RUNTIME DESTINATION "tools" COMPONENT dxgi)
install(TARGETS audio-info RUNTIME DESTINATION "tools" COMPONENT audio)

# Optional but required to enable native offline SBS conversion in an installed package.
if(SUNSHINE_OFFLINE_FFMPEG)
    install(FILES "${SUNSHINE_OFFLINE_FFMPEG}"
            DESTINATION "tools"
            RENAME "ffmpeg.exe"
            COMPONENT application)
    install(FILES "${SUNSHINE_OFFLINE_FFPROBE}"
            DESTINATION "tools"
            RENAME "ffprobe.exe"
            COMPONENT application)
endif()

# Mandatory tools
install(TARGETS sunshinesvc RUNTIME DESTINATION "tools" COMPONENT application)

# Drivers
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/drivers/sudovda"
        DESTINATION "drivers"
        COMPONENT sudovda)

# Mandatory scripts
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/service/"
        DESTINATION "scripts"
        COMPONENT assets)
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/migration/"
        DESTINATION "scripts"
        COMPONENT assets)
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/path/"
        DESTINATION "scripts"
        COMPONENT assets)

# Configurable options for the service
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/autostart/"
        DESTINATION "scripts"
        COMPONENT autostart)

# scripts
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/firewall/"
        DESTINATION "scripts"
        COMPONENT firewall)
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/gamepad/"
        DESTINATION "scripts"
        COMPONENT gamepad)

# Sunshine assets
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/assets/"
        DESTINATION "${SUNSHINE_ASSETS_DIR}"
        COMPONENT assets)

# Stage bundled models with their provenance when either changes in an incremental build.
set(windows_assets_dir "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/assets")
set(depth_model prod_dav2_zipdepth_c2x_high_opset18)
file(GLOB_RECURSE bundled_models CONFIGURE_DEPENDS RELATIVE "${windows_assets_dir}" "${windows_assets_dir}/models/*")
list(APPEND bundled_models "${depth_model}.onnx" "${depth_model}.provenance.json")
foreach(model IN LISTS bundled_models)
    configure_file("${windows_assets_dir}/${model}" "${CMAKE_BINARY_DIR}/assets/${model}" COPYONLY)
endforeach()
# Copy the remaining assets for running without install.
file(COPY "${windows_assets_dir}/"
        DESTINATION "${CMAKE_BINARY_DIR}/assets"
        PATTERN "${depth_model}.onnx" EXCLUDE
        PATTERN "${depth_model}.provenance.json" EXCLUDE
        PATTERN "models" EXCLUDE
        PATTERN "shaders" EXCLUDE)
# use junction for shaders directory
cmake_path(CONVERT "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/assets/shaders"
        TO_NATIVE_PATH_LIST shaders_in_build_src_native)
cmake_path(CONVERT "${CMAKE_BINARY_DIR}/assets/shaders" TO_NATIVE_PATH_LIST shaders_in_build_dest_native)
if(NOT IS_DIRECTORY "${shaders_in_build_src_native}")
    message(FATAL_ERROR "Shader source directory is missing at ${shaders_in_build_src_native}")
endif()
if(NOT EXISTS "${shaders_in_build_dest_native}")
    execute_process(COMMAND cmd.exe /d /c mklink /J "${shaders_in_build_dest_native}" "${shaders_in_build_src_native}"
            COMMAND_ERROR_IS_FATAL ANY)
endif()
# A pre-existing directory can silently serve shaders from another checkout.
# Pass native paths as data so spaces and PowerShell syntax in them are harmless.
execute_process(COMMAND "${CMAKE_COMMAND}" -E env
        "APOLLO_SHADER_DEST=${shaders_in_build_dest_native}"
        "APOLLO_SHADER_SRC=${shaders_in_build_src_native}"
        powershell.exe -NoProfile -NonInteractive -Command
        [=[
        $ErrorActionPreference = 'Stop'
        $item = Get-Item -LiteralPath $env:APOLLO_SHADER_DEST -Force
        if ($item.LinkType -ne 'Junction' -or
            [IO.Path]::GetFullPath($item.Target[0]) -ne [IO.Path]::GetFullPath($env:APOLLO_SHADER_SRC)) {
            exit 1
        }
        ]=] RESULT_VARIABLE shader_check)
if(NOT shader_check STREQUAL "0")
    message(FATAL_ERROR "Expected ${shaders_in_build_dest_native} to be a junction to ${shaders_in_build_src_native}. Inspect the existing directory or use a clean build directory.")
endif()
set(required_shader "${CMAKE_BINARY_DIR}/assets/shaders/directx/include/ui_pin_band_shared.hlsl")
if(NOT EXISTS "${required_shader}" OR IS_DIRECTORY "${required_shader}")
    message(FATAL_ERROR "Required shader is missing through the build junction at ${required_shader}")
endif()

set(CPACK_PACKAGE_ICON "${CMAKE_SOURCE_DIR}\\\\sunshine3d.ico")

# Keep the Apollo upgrade identity while using the product's current name and directory.
set(CPACK_NSIS_PACKAGE_NAME "${PROJECT_DISPLAY_NAME}")
set(CPACK_NSIS_DISPLAY_NAME "${PROJECT_DISPLAY_NAME}")
set(CPACK_PACKAGE_INSTALL_REGISTRY_KEY "Apollo")

# The name of the directory that will be created in C:/Program files/
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Sunshine3D")

# Setting components groups and dependencies
set(CPACK_COMPONENT_GROUP_CORE_EXPANDED true)

# sunshine binary
set(CPACK_COMPONENT_APPLICATION_DISPLAY_NAME "${PROJECT_DISPLAY_NAME}")
set(CPACK_COMPONENT_APPLICATION_DESCRIPTION "${PROJECT_DISPLAY_NAME} main application and required components.")
set(CPACK_COMPONENT_APPLICATION_GROUP "Core")
set(CPACK_COMPONENT_APPLICATION_REQUIRED true)
set(CPACK_COMPONENT_APPLICATION_DEPENDS assets)

# service auto-start script
set(CPACK_COMPONENT_AUTOSTART_DISPLAY_NAME "Launch on Startup")
set(CPACK_COMPONENT_AUTOSTART_DESCRIPTION "If enabled, launches Sunshine 3D automatically on system startup.")
set(CPACK_COMPONENT_AUTOSTART_GROUP "Core")

# assets
set(CPACK_COMPONENT_ASSETS_DISPLAY_NAME "Required Assets")
set(CPACK_COMPONENT_ASSETS_DESCRIPTION "Shaders, default box art, and web UI.")
set(CPACK_COMPONENT_ASSETS_GROUP "Core")
set(CPACK_COMPONENT_ASSETS_REQUIRED true)

# drivers
set(CPACK_COMPONENT_SUDOVDA_DISPLAY_NAME "SudoVDA")
set(CPACK_COMPONENT_SUDOVDA_DESCRIPTION "Driver required for Virtual Display to function.")
set(CPACK_COMPONENT_SUDOVDA_GROUP "Drivers")
set(CPACK_COMPONENT_SUDOVDA_REQUIRED true)

# audio tool
set(CPACK_COMPONENT_AUDIO_DISPLAY_NAME "audio-info")
set(CPACK_COMPONENT_AUDIO_DESCRIPTION "CLI tool providing information about sound devices.")
set(CPACK_COMPONENT_AUDIO_GROUP "Tools")

# display tool
set(CPACK_COMPONENT_DXGI_DISPLAY_NAME "dxgi-info")
set(CPACK_COMPONENT_DXGI_DESCRIPTION "CLI tool providing information about graphics cards and displays.")
set(CPACK_COMPONENT_DXGI_GROUP "Tools")

# firewall scripts
set(CPACK_COMPONENT_FIREWALL_DISPLAY_NAME "Add Firewall Exclusions")
set(CPACK_COMPONENT_FIREWALL_DESCRIPTION "Scripts to enable or disable firewall rules.")
set(CPACK_COMPONENT_FIREWALL_GROUP "Scripts")

# gamepad scripts
set(CPACK_COMPONENT_GAMEPAD_DISPLAY_NAME "Virtual Gamepad")
set(CPACK_COMPONENT_GAMEPAD_DESCRIPTION "Scripts to install and uninstall Virtual Gamepad.")
set(CPACK_COMPONENT_GAMEPAD_GROUP "Scripts")

# include specific packaging
include(${CMAKE_MODULE_PATH}/packaging/windows_client_drivers.cmake)
include(${CMAKE_MODULE_PATH}/packaging/windows_nsis.cmake)
