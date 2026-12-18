# windows specific compile definitions

enable_language(RC)
set(CMAKE_RC_COMPILER windres)
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static")

# gcc complains about misleading indentation in some mingw includes
list(APPEND SUNSHINE_COMPILE_OPTIONS -Wno-misleading-indentation)

# see gcc bug 98723
add_definitions(-DUSE_BOOST_REGEX)

# curl
add_definitions(-DCURL_STATICLIB)
include_directories(SYSTEM ${CURL_STATIC_INCLUDE_DIRS})
link_directories(${CURL_STATIC_LIBRARY_DIRS})

# extra tools/binaries for audio/display devices
add_subdirectory(tools)  # todo - this is temporary, only tools for Windows are needed, for now

# nvidia
include_directories(SYSTEM "${CMAKE_SOURCE_DIR}/third-party/nvapi-open-source-sdk")
file(GLOB NVPREFS_FILES CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/third-party/nvapi-open-source-sdk/*.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/nvprefs/*.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/nvprefs/*.h")

# vigem
include_directories(SYSTEM "${CMAKE_SOURCE_DIR}/third-party/ViGEmClient/include")

# Sunshine 3D icon
if(NOT DEFINED PROJECT_ICON_PATH)
    set(PROJECT_ICON_PATH "${CMAKE_SOURCE_DIR}/sunshine3d.ico")
endif()

# Create a separate object library for the RC file with minimal includes
add_library(sunshine_rc_object OBJECT "${CMAKE_SOURCE_DIR}/src/platform/windows/windows.rc")

# Set minimal properties for RC compilation - only what's needed for the resource file
# Otherwise compilation can fail due to "line too long" errors
set_target_properties(sunshine_rc_object PROPERTIES
    COMPILE_DEFINITIONS "PROJECT_ICON_PATH=${PROJECT_ICON_PATH};PROJECT_NAME=${PROJECT_NAME};PROJECT_DISPLAY_NAME=${PROJECT_DISPLAY_NAME};PROJECT_VENDOR=${SUNSHINE_PUBLISHER_NAME};PROJECT_VERSION=${PROJECT_VERSION};PROJECT_VERSION_MAJOR=${PROJECT_VERSION_MAJOR};PROJECT_VERSION_MINOR=${PROJECT_VERSION_MINOR};PROJECT_VERSION_PATCH=${PROJECT_VERSION_PATCH}"  # cmake-lint: disable=C0301
    INCLUDE_DIRECTORIES ""
)

set(PLATFORM_TARGET_FILES
        "${CMAKE_SOURCE_DIR}/src/platform/windows/publish.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/misc.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/misc.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/explorer_restart.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/explorer_restart.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/network_win32.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/process_launch.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/process_launch.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/scheduling_win32.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/scheduling_win32.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/user_token.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/user_token.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/input.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ds5/ds5_sidecar_client.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/microphone.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/display.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/display_config.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/display_config.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/display_base.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/display_vram.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/display_vram_capture.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/display_vram_internal.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/display_vram_shaders.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/local_presenter.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/local_presenter_window.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/local_presenter_window.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/local_rgb_converter.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/local_shutter_frame_ring.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/local_shutter_session.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/local_shutter_session.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/local_shutter_slot_timing.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/text_game_text.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/text_game_text.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/reshade_bridge.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/reshade_bridge.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_anti_cheat.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_anti_cheat.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_installation.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_installation.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_detection.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_detection.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_text_hook.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_text_hook.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_setup.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_setup.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sbs_cursor.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sbs_cursor.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_debug_dump.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_debug_dump.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_debug_preview.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_debug_preview.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game_export_pipeline.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/display_wgc.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/foreground_window_region.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/foreground_window_region.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/host_sbs_authority_tracker.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/host_sbs_authority_tracker.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/host_sbs_pipeline.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/host_sbs_pipeline.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/host_sbs_v2_renderer.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/host_sbs_v2_renderer.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/video_dom_client.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/video_dom_client.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/host3d_subtitle_apps.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/host3d_subtitle_apps.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/video_player_context.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/video_player_context.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sbs_debug_dump.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sbs_debug_dump.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sbs_debug_dump_validate.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sbs_debug_dump_validate.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sbs_debug_dump_package.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sbs_debug_dump_package.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sbs_debug_dump_staging.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sbs_debug_dump_staging.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/audio.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_arbiter.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_arbiter.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_ccd.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_ccd.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_config_store.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_config_store.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_devices.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_devices.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_requests.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_security.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_security.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_session.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_session.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_topology_journal.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_topology_journal.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_virtual_source.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/ar_glasses_virtual_source.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/open3d_emitter.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/open3d_emitter.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/monitor_desktop_handoff.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/monitor_desktop_handoff.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/rayneo_wear_monitor.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/rayneo_wear_monitor.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/virtual_display.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/virtual_display.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/virtual_display_detach.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/sudovda_driver.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/virtual_display_session.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/virtual_display_session.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/primary_display.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/primary_display.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/primary_display_journal.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/primary_display_journal.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/primary_display_manager.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/primary_display_manager.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/primary_display_topology.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/primary_display_topology.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/primary_display_win32.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/primary_display_win32.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/utils.h"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/utils.cpp"
        "${CMAKE_SOURCE_DIR}/third-party/sudovda/sudovda-ioctl.h"
        "${CMAKE_SOURCE_DIR}/third-party/sudovda/sudovda.h"
        "${CMAKE_SOURCE_DIR}/third-party/ViGEmClient/src/ViGEmClient.cpp"
        "${CMAKE_SOURCE_DIR}/third-party/ViGEmClient/include/ViGEm/Client.h"
        "${CMAKE_SOURCE_DIR}/third-party/ViGEmClient/include/ViGEm/Common.h"
        "${CMAKE_SOURCE_DIR}/third-party/ViGEmClient/include/ViGEm/Util.h"
        "${CMAKE_SOURCE_DIR}/third-party/ViGEmClient/include/ViGEm/km/BusShared.h"
        ${NVPREFS_FILES})

set(OPENSSL_LIBRARIES
        libssl.a
        libcrypto.a)

list(PREPEND PLATFORM_LIBRARIES
        ${CURL_STATIC_LIBRARIES}
        avrt
        cfgmgr32
        # Resolve D3DKMT through its documented GDI32 provider before D3D11 re-exports.
        gdi32
        d3d11
        D3DCompiler
        dnsapi
        dwmapi
        dxgi
        hid
        iphlpapi
        ksuser
        libssp.a
        libstdc++.a
        libwinpthread.a
        minhook::minhook
        ntdll
        ole32
        powrprof
        qwave
        setupapi
        shlwapi
        synchronization.lib
        userenv
        version
        windowscodecs
        wlanapi
        ws2_32
        wsock32
        z
)

list(APPEND PLATFORM_TARGET_FILES
        "${CMAKE_SOURCE_DIR}/third-party/tray/src/tray_windows.c")

# Same CPU-only preview publisher as live Game 3D dumps, for previously captured packages.
add_executable(preview_game3d_dump EXCLUDE_FROM_ALL
        "${CMAKE_SOURCE_DIR}/tools/reshade/preview_game3d_dump.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/game3d_debug_preview.cpp")
set_target_properties(preview_game3d_dump PROPERTIES CXX_STANDARD 23 LINK_SEARCH_START_STATIC 1)
target_include_directories(preview_game3d_dump PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(preview_game3d_dump PRIVATE nlohmann_json::nlohmann_json z)
