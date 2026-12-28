# common compile definitions
# this file will also load platform specific definitions

list(APPEND SUNSHINE_COMPILE_OPTIONS -Wall -Wno-sign-compare)
# Wall - enable all warnings
# Werror - treat warnings as errors
# Wno-maybe-uninitialized/Wno-uninitialized - disable warnings for maybe uninitialized variables
# Wno-sign-compare - disable warnings for signed/unsigned comparisons
# Wno-restrict - disable warnings for memory overlap
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # GCC specific compile options

    # GCC 12 and higher will complain about maybe-uninitialized
    if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 12)
        list(APPEND SUNSHINE_COMPILE_OPTIONS -Wno-maybe-uninitialized)

        # Disable the bogus warning that may prevent compilation (only for GCC 12).
        # See https://gcc.gnu.org/bugzilla/show_bug.cgi?id=105651.
        if(CMAKE_CXX_COMPILER_VERSION VERSION_LESS 13)
            list(APPEND SUNSHINE_COMPILE_OPTIONS -Wno-restrict)
        endif()
    endif()
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    # Clang specific compile options

    # Clang doesn't actually complain about this this, so disabling for now
    # list(APPEND SUNSHINE_COMPILE_OPTIONS -Wno-uninitialized)
endif()
if(BUILD_WERROR)
    list(APPEND SUNSHINE_COMPILE_OPTIONS -Werror)
endif()

# setup assets directory
if(NOT SUNSHINE_ASSETS_DIR)
    set(SUNSHINE_ASSETS_DIR "assets")
endif()

# Apollo supports only the native Windows/NVIDIA host path.
include(${CMAKE_MODULE_PATH}/compile_definitions/windows.cmake)

# This submodule is Apollo's authoritative NVENC API contract. Keep it ahead of the
# dependency bundle, which can carry an older copy of the same ffnvcodec headers.
include_directories(BEFORE "${CMAKE_SOURCE_DIR}/third-party/nv-codec-headers/include")
file(GLOB NVENC_SOURCES CONFIGURE_DEPENDS "src/nvenc/*.cpp" "src/nvenc/*.h")
list(APPEND PLATFORM_TARGET_FILES ${NVENC_SOURCES})

set(SUNSHINE_TARGET_FILES
        "${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/Input.h"
        "${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/Rtsp.h"
        "${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/RtspParser.c"
        "${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/Video.h"
        "${CMAKE_SOURCE_DIR}/third-party/nanors/deps/obl/oblas_common.c"
        "${CMAKE_SOURCE_DIR}/third-party/nanors/deps/obl/oblas_lite.c"
        "${CMAKE_SOURCE_DIR}/third-party/nanors/rs.c"
        "${CMAKE_SOURCE_DIR}/third-party/tray/src/tray.h"
        "${CMAKE_SOURCE_DIR}/src/utility.h"
        "${CMAKE_SOURCE_DIR}/src/uuid.h"
        "${CMAKE_SOURCE_DIR}/src/config.h"
        "${CMAKE_SOURCE_DIR}/src/config.cpp"
        "${CMAKE_SOURCE_DIR}/src/stereo_depth.h"
        "${CMAKE_SOURCE_DIR}/src/stereo_depth_settings.h"
        "${CMAKE_SOURCE_DIR}/src/stereo_depth_settings.cpp"
        "${CMAKE_SOURCE_DIR}/src/client_features.h"
        "${CMAKE_SOURCE_DIR}/src/microphone.h"
        "${CMAKE_SOURCE_DIR}/src/microphone.cpp"
        "${CMAKE_SOURCE_DIR}/src/display_device.h"
        "${CMAKE_SOURCE_DIR}/src/display_device.cpp"
        "${CMAKE_SOURCE_DIR}/src/entry_handler.cpp"
        "${CMAKE_SOURCE_DIR}/src/entry_handler.h"
        "${CMAKE_SOURCE_DIR}/src/file_handler.cpp"
        "${CMAKE_SOURCE_DIR}/src/file_handler.h"
        "${CMAKE_SOURCE_DIR}/src/globals.cpp"
        "${CMAKE_SOURCE_DIR}/src/globals.h"
        "${CMAKE_SOURCE_DIR}/src/logging.cpp"
        "${CMAKE_SOURCE_DIR}/src/logging.h"
        "${CMAKE_SOURCE_DIR}/src/main.cpp"
        "${CMAKE_SOURCE_DIR}/src/main.h"
        "${CMAKE_SOURCE_DIR}/src/crypto.cpp"
        "${CMAKE_SOURCE_DIR}/src/crypto.h"
        "${CMAKE_SOURCE_DIR}/src/nvhttp.cpp"
        "${CMAKE_SOURCE_DIR}/src/nvhttp.h"
        "${CMAKE_SOURCE_DIR}/src/nvhttp_client_store.cpp"
        "${CMAKE_SOURCE_DIR}/src/nvhttp_internal.h"
        "${CMAKE_SOURCE_DIR}/src/nvhttp_pairing.cpp"
        "${CMAKE_SOURCE_DIR}/src/httpcommon.cpp"
        "${CMAKE_SOURCE_DIR}/src/httpcommon.h"
        "${CMAKE_SOURCE_DIR}/src/confighttp.cpp"
        "${CMAKE_SOURCE_DIR}/src/confighttp.h"
        "${CMAKE_SOURCE_DIR}/src/confighttp_apps.cpp"
        "${CMAKE_SOURCE_DIR}/src/confighttp_clients.cpp"
        "${CMAKE_SOURCE_DIR}/src/confighttp_common.cpp"
        "${CMAKE_SOURCE_DIR}/src/confighttp_common.h"
        "${CMAKE_SOURCE_DIR}/src/confighttp_config.cpp"
        "${CMAKE_SOURCE_DIR}/src/confighttp_game3d.cpp"
        "${CMAKE_SOURCE_DIR}/src/confighttp_local_display.cpp"
        "${CMAKE_SOURCE_DIR}/src/confighttp_offline_sbs.cpp"
        "${CMAKE_SOURCE_DIR}/src/confighttp_pages.cpp"
        "${CMAKE_SOURCE_DIR}/src/confighttp_routes.h"
        "${CMAKE_SOURCE_DIR}/src/rtsp.cpp"
        "${CMAKE_SOURCE_DIR}/src/rtsp.h"
        "${CMAKE_SOURCE_DIR}/src/stream.cpp"
        "${CMAKE_SOURCE_DIR}/src/stream.h"
        "${CMAKE_SOURCE_DIR}/src/stream_control.cpp"
        "${CMAKE_SOURCE_DIR}/src/stream_internal.h"
        "${CMAKE_SOURCE_DIR}/src/stream_live_mode.cpp"
        "${CMAKE_SOURCE_DIR}/src/stream_media.cpp"
        "${CMAKE_SOURCE_DIR}/src/stream_platform_lifecycle.cpp"
        "${CMAKE_SOURCE_DIR}/src/stream_wire.cpp"
        "${CMAKE_SOURCE_DIR}/src/atomic_presentation.cpp"
        "${CMAKE_SOURCE_DIR}/src/atomic_presentation.h"
        "${CMAKE_SOURCE_DIR}/src/video.cpp"
        "${CMAKE_SOURCE_DIR}/src/video.h"
        "${CMAKE_SOURCE_DIR}/src/capture_display_retirement.cpp"
        "${CMAKE_SOURCE_DIR}/src/capture_display_retirement.h"
        "${CMAKE_SOURCE_DIR}/src/video_capture_generation.cpp"
        "${CMAKE_SOURCE_DIR}/src/video_capture_generation.h"
        "${CMAKE_SOURCE_DIR}/src/video_capture_session.cpp"
        "${CMAKE_SOURCE_DIR}/src/video_encode_session.h"
        "${CMAKE_SOURCE_DIR}/src/video_encode_session.cpp"
        "${CMAKE_SOURCE_DIR}/src/video_internal.h"
        "${CMAKE_SOURCE_DIR}/src/native_encode_owner.cpp"
        "${CMAKE_SOURCE_DIR}/src/native_encode_owner.h"
        "${CMAKE_SOURCE_DIR}/src/video_colorspace.cpp"
        "${CMAKE_SOURCE_DIR}/src/video_colorspace.h"
        "${CMAKE_SOURCE_DIR}/src/input.cpp"
        "${CMAKE_SOURCE_DIR}/src/input.h"
        "${CMAKE_SOURCE_DIR}/src/audio.cpp"
        "${CMAKE_SOURCE_DIR}/src/audio.h"
        "${CMAKE_SOURCE_DIR}/src/model_manager.cpp"
        "${CMAKE_SOURCE_DIR}/src/model_manager.h"
        "${CMAKE_SOURCE_DIR}/src/cuda_conditional_graph.cpp"
        "${CMAKE_SOURCE_DIR}/src/cuda_conditional_graph.h"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/shader_cache.cpp"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/shader_cache.h"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/depth_field.cpp"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/depth_field.h"
        "${CMAKE_SOURCE_DIR}/src/depth_coordinate_v2.h"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/resolution.h"
        "${CMAKE_SOURCE_DIR}/src/prod_zipdepth_convex2x.h"
        "${CMAKE_SOURCE_DIR}/src/video_depth_estimator.cpp"
        "${CMAKE_SOURCE_DIR}/src/video_depth_estimator_authentication.cpp"
        "${CMAKE_SOURCE_DIR}/src/video_depth_estimator.h"
        "${CMAKE_SOURCE_DIR}/src/tensorrt_engine_pool.cpp"
        "${CMAKE_SOURCE_DIR}/src/tensorrt_engine_pool.h"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/text_mask_gpu.h"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/text_protection.h"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/publication_readback.cpp"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/publication_readback.h"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/depth_gpu_timing.cpp"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/depth_gpu_timing.h"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/root_completion.h"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/depth_diagnostics.h"
        "${CMAKE_SOURCE_DIR}/src/live_model_preparation.cpp"
        "${CMAKE_SOURCE_DIR}/src/live_model_preparation.h"
        "${CMAKE_SOURCE_DIR}/src/live_model_preparation_test.h"
        "${CMAKE_SOURCE_DIR}/src/host_sbs/observation_handoff.h"
        "${CMAKE_SOURCE_DIR}/src/sbs_perf.cpp"
        "${CMAKE_SOURCE_DIR}/src/sbs_perf.h"
        "${CMAKE_SOURCE_DIR}/src/sbs_bench_harness.cpp"
        "${CMAKE_SOURCE_DIR}/src/sbs_bench_harness.h"
        "${CMAKE_SOURCE_DIR}/src/sbs_bench_harness_internal.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_contract.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_wire_contract.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_wire_contract.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_filesystem.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_filesystem.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_job.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_job.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_job_files.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_job_files.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_job_names.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_job_names.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_job_worker.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_job_worker.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_service_owner.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_worker.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_worker.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_worker_ffmpeg.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_worker_ffmpeg.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_worker_io.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_worker_io.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_worker_probe.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_worker_probe.h"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_pipeline.cpp"
        "${CMAKE_SOURCE_DIR}/src/offline_sbs_runner.h"
        "${CMAKE_SOURCE_DIR}/src/gpu_workload_arbiter.cpp"
        "${CMAKE_SOURCE_DIR}/src/gpu_workload_arbiter.h"
        "${CMAKE_SOURCE_DIR}/src/platform/common.h"
        "${CMAKE_SOURCE_DIR}/src/apps_store.cpp"
        "${CMAKE_SOURCE_DIR}/src/apps_store.h"
        "${CMAKE_SOURCE_DIR}/src/process.cpp"
        "${CMAKE_SOURCE_DIR}/src/process.h"
        "${CMAKE_SOURCE_DIR}/src/process_display_context.h"
        "${CMAKE_SOURCE_DIR}/src/virtual_display_lifecycle.cpp"
        "${CMAKE_SOURCE_DIR}/src/virtual_display_lifecycle.h"
        "${CMAKE_SOURCE_DIR}/src/network.cpp"
        "${CMAKE_SOURCE_DIR}/src/network.h"
        "${CMAKE_SOURCE_DIR}/src/system_tray.cpp"
        "${CMAKE_SOURCE_DIR}/src/system_tray.h"
        "${CMAKE_SOURCE_DIR}/src/task_pool.h"
        "${CMAKE_SOURCE_DIR}/src/thread_pool.h"
        "${CMAKE_SOURCE_DIR}/src/thread_safe.h"
        "${CMAKE_SOURCE_DIR}/src/sync.h"
        "${CMAKE_SOURCE_DIR}/src/stat_trackers.h"
        "${CMAKE_SOURCE_DIR}/src/stat_trackers.cpp"
        ${PLATFORM_TARGET_FILES})

if(NOT SUNSHINE_ASSETS_DIR_DEF)
    set(SUNSHINE_ASSETS_DIR_DEF "${SUNSHINE_ASSETS_DIR}")
endif()
list(APPEND SUNSHINE_DEFINITIONS SUNSHINE_ASSETS_DIR="${SUNSHINE_ASSETS_DIR_DEF}")

# Publisher metadata
list(APPEND SUNSHINE_DEFINITIONS SUNSHINE_PUBLISHER_NAME="${SUNSHINE_PUBLISHER_NAME}")
list(APPEND SUNSHINE_DEFINITIONS SUNSHINE_PUBLISHER_WEBSITE="${SUNSHINE_PUBLISHER_WEBSITE}")
list(APPEND SUNSHINE_DEFINITIONS SUNSHINE_PUBLISHER_ISSUE_URL="${SUNSHINE_PUBLISHER_ISSUE_URL}")

include_directories(BEFORE "${CMAKE_SOURCE_DIR}")

include_directories(
        BEFORE
        SYSTEM
        "${CMAKE_SOURCE_DIR}/third-party"
        "${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/enet/include"
        "${CMAKE_SOURCE_DIR}/third-party/nanors"
        "${CMAKE_SOURCE_DIR}/third-party/nanors/deps/obl"
        ${Boost_INCLUDE_DIRS}
)

list(APPEND SUNSHINE_EXTERNAL_LIBRARIES
        ${CMAKE_THREAD_LIBS_INIT}
        enet
        libdisplaydevice::display_device
        nlohmann_json::nlohmann_json
        opus
        ${Boost_LIBRARIES}
        ${OPENSSL_LIBRARIES}
        ${PLATFORM_LIBRARIES})
