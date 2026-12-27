# Builds the Game 3D ReShade add-on (SunshineSBS.addon64), its test builds, the replay tools,
# and the source checks.
cmake_minimum_required(VERSION 3.24)
project(SunshineReShadeSBS LANGUAGES CXX)

find_package(nlohmann_json 3.11 CONFIG REQUIRED)
include("${CMAKE_CURRENT_SOURCE_DIR}/check_ui_pin_band.cmake")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/game3d_native.hlsl" GAME3D_HLSL)
# Keep the standalone replay source in sync with the Host AI slider curve.
set(VOLUME_OWNER "${CMAKE_CURRENT_SOURCE_DIR}/../../src_assets/windows/assets/shaders/directx/include/volume_control_shared.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VOLUME_OWNER}")
file(READ "${VOLUME_OWNER}" VOLUME_SHADER)
string(FIND "${GAME3D_HLSL}" "// BEGIN GENERATED SHARED VOLUME\n${VOLUME_SHADER}// END GENERATED SHARED VOLUME" VOLUME_OFFSET)
if(VOLUME_OFFSET EQUAL -1)
  message(FATAL_ERROR "Game 3D Volume curve differs from its shared owner. Run tools/reshade/generate_ui_pin_band.py")
endif()
# C++ raw string literals use normalized source newlines even in a CRLF checkout.
# Fingerprint the embedded shader, rather than the checkout's line-ending choice.
string(REPLACE "\r\n" "\n" GAME3D_HLSL "${GAME3D_HLSL}")
string(SHA256 SUNSHINE_GAME3D_SHADER_SHA256 "${GAME3D_HLSL}")
execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  OUTPUT_VARIABLE SUNSHINE_GAME3D_BUILD_REVISION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT SUNSHINE_GAME3D_BUILD_REVISION)
  set(SUNSHINE_GAME3D_BUILD_REVISION "unknown")
endif()
# Staged and unstaged edits of tracked files both count (against HEAD).
execute_process(COMMAND git diff --quiet HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  RESULT_VARIABLE SUNSHINE_GAME3D_DIRTY ERROR_QUIET)
if(NOT SUNSHINE_GAME3D_DIRTY EQUAL 0)
  string(APPEND SUNSHINE_GAME3D_BUILD_REVISION "-dirty")
endif()
# Dump 3D's build.revision is the HEAD of the last configure, so the configure
# re-runs whenever this worktree's HEAD moves (a commit, checkout or pull): it
# depends on the worktree's HEAD file and its branch's loose ref, which change
# with nothing else. A packed branch has no loose ref until its next commit
# creates one, so then it depends on that ref's directory and packed-refs
# instead (other branches' updates there re-run only the configure). Only
# game3d_build_info.cpp has the revision, so a new one recompiles that small
# file and relinks. The shader's hash is in the generated game3d_shader_source.h
# beside its source: as a definition of every file, it would make a shader edit
# recompile them all.
execute_process(COMMAND git rev-parse --path-format=absolute --git-path HEAD
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" OUTPUT_VARIABLE sunshine_git_files
  OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git symbolic-ref -q HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  OUTPUT_VARIABLE sunshine_git_branch OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(sunshine_git_branch)
  execute_process(COMMAND git rev-parse --path-format=absolute --git-path "${sunshine_git_branch}" --git-path packed-refs
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" OUTPUT_VARIABLE sunshine_git_refs
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  string(REPLACE "\n" ";" sunshine_git_refs "${sunshine_git_refs}")
  list(LENGTH sunshine_git_refs sunshine_git_ref_count)
  if(sunshine_git_ref_count EQUAL 2)
    list(GET sunshine_git_refs 0 sunshine_git_ref)
    list(GET sunshine_git_refs 1 sunshine_git_packed_refs)
    if(EXISTS "${sunshine_git_ref}")
      list(APPEND sunshine_git_files "${sunshine_git_ref}")
    else()
      get_filename_component(sunshine_git_ref_directory "${sunshine_git_ref}" DIRECTORY)
      while(sunshine_git_ref_directory AND NOT EXISTS "${sunshine_git_ref_directory}")
        get_filename_component(sunshine_git_ref_parent "${sunshine_git_ref_directory}" DIRECTORY)
        if(sunshine_git_ref_parent STREQUAL sunshine_git_ref_directory)
          break()
        endif()
        set(sunshine_git_ref_directory "${sunshine_git_ref_parent}")
      endwhile()
      list(APPEND sunshine_git_files "${sunshine_git_ref_directory}" "${sunshine_git_packed_refs}")
    endif()
  endif()
endif()
set(sunshine_git_watched FALSE)
foreach(sunshine_git_file IN LISTS sunshine_git_files)
  if(EXISTS "${sunshine_git_file}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${sunshine_git_file}")
    set(sunshine_git_watched TRUE)
  endif()
endforeach()
if(NOT sunshine_git_watched)
  message(STATUS "Game 3D build.revision: no git HEAD file found; the revision changes only at the next configure")
endif()
set_property(SOURCE game3d_build_info.cpp APPEND PROPERTY COMPILE_DEFINITIONS
  SUNSHINE_GAME3D_BUILD_REVISION="${SUNSHINE_GAME3D_BUILD_REVISION}")
# The UI decision framework's pure CPU policy (game3d_ui_policy.cpp): the add-on,
# the replays and the policy tests link the same bodies.
add_library(sunshine_game3d_ui_policy STATIC game3d_ui_policy.cpp)
target_compile_features(sunshine_game3d_ui_policy PUBLIC cxx_std_17)
add_library(sunshine_game3d_diagnostics STATIC game3d_diagnostic_metadata.cpp game3d_build_info.cpp)
target_compile_features(sunshine_game3d_diagnostics PUBLIC cxx_std_17)
target_link_libraries(sunshine_game3d_diagnostics PUBLIC nlohmann_json::nlohmann_json version)
target_include_directories(sunshine_game3d_diagnostics PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(sunshine_game3d_diagnostics PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "This exporter currently supports 64-bit Windows games only")
endif()

# The SDK is header-only. An existing checkout may be used for an offline build.
# Older than the runtime install-runtime.ps1 installs: ReShade refuses an add-on built for a newer
# API than its own (docs/reshade-sbs.md, ReShade versions).
set(RESHADE_SDK_DIR "" CACHE PATH "ReShade v6.8.0 source directory")
if(NOT RESHADE_SDK_DIR)
  include(FetchContent)
  FetchContent_Declare(reshade_sdk
    GIT_REPOSITORY https://github.com/crosire/reshade.git
    GIT_TAG 18deaa52de0c425a78b329e9cb3c497281cd00ec
    GIT_SUBMODULES ""
    SOURCE_SUBDIR sunshine-no-cmake-project)
  FetchContent_MakeAvailable(reshade_sdk)
  set(RESHADE_SDK_DIR "${reshade_sdk_SOURCE_DIR}")
endif()

# Only declarations are used: all ImGui calls go through ReShade's public function
# table. Pin its exact ABI, including the draw-callback payload and texture layout.
set(RESHADE_IMGUI_DIR "" CACHE PATH "ImGui headers at ReShade 6.8.0's pinned revision")
if(NOT RESHADE_IMGUI_DIR)
  include(FetchContent)
  FetchContent_Declare(reshade_imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG 3912b3d9a9c1b3f17431aebafd86d2f40ee6e59c
    SOURCE_SUBDIR sunshine-no-cmake-project)
  FetchContent_MakeAvailable(reshade_imgui)
  set(RESHADE_IMGUI_DIR "${reshade_imgui_SOURCE_DIR}")
endif()
foreach(imgui_header IN ITEMS imgui.h imconfig.h)
  file(READ "${RESHADE_IMGUI_DIR}/${imgui_header}" imgui_header_text)
  string(REPLACE "\r\n" "\n" imgui_header_text "${imgui_header_text}")
  string(SHA256 imgui_header_hash "${imgui_header_text}")
  if(imgui_header STREQUAL "imgui.h")
    set(imgui_expected_hash "07562842049eaca4e47c3fcdcc9d8eafd442695b9856d6f6639e92e1bb6c737e")
  else()
    set(imgui_expected_hash "6e5687893594ebfaf8569280cfea83d025904a8a4e23bec073086f6c5bc8f7fb")
  endif()
  if(NOT imgui_header_hash STREQUAL imgui_expected_hash)
    message(FATAL_ERROR "Overlay capture requires the exact pinned ImGui 19250 ${imgui_header}")
  endif()
endforeach()
file(READ "${RESHADE_SDK_DIR}/LICENSE.md" reshade_license)
file(READ "${RESHADE_IMGUI_DIR}/LICENSE.txt" imgui_license)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../../LICENSE" sunshine_license)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/MinHook-LICENSE.txt" minhook_license)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/streamline_camera_license.txt" streamline_license)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/nlohmann_json_LICENSE.MIT" json_license)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/SunshineSBS-LICENSES.txt"
  "Sunshine SBS is GPL-3.0-only. Project: https://github.com/dcatcher9/Apollo-3D\n${sunshine_license}\n\n"
  "ReShade SDK, adapted GUI shaders and Generic Depth-derived integrated scene-depth selector:\n${reshade_license}\n\n"
  "ImGui public declarations:\n${imgui_license}\n\n"
  "MinHook (passive camera and depth-content observation):\n${minhook_license}\n\n"
  "NVIDIA Streamline public ABI declarations:\n${streamline_license}\n\n"
  "JSON for Modern C++ (diagnostic metadata):\n${json_license}\n")

# Same static hooking dependency used by the Windows host. No hook DLL is
# installed into games and no Streamline binary is replaced by the probe.
find_path(SUNSHINE_MINHOOK_INCLUDE_DIR MinHook.h REQUIRED)
if(MINGW)
  # find_library prefers libMinHook.dll.a in UCRT64. That import archive would
  # silently add a MinHook DLL dependency to the installed game add-on.
  find_file(SUNSHINE_MINHOOK_STATIC_LIBRARY NAMES libMinHook.a
    HINTS "${SUNSHINE_MINHOOK_INCLUDE_DIR}/../lib" REQUIRED)
  set(SUNSHINE_MINHOOK_LIBRARY "${SUNSHINE_MINHOOK_STATIC_LIBRARY}" CACHE FILEPATH
    "Static MinHook archive used by the self-contained add-on" FORCE)
else()
  find_library(SUNSHINE_MINHOOK_LIBRARY NAMES MinHook minhook REQUIRED)
endif()
add_library(sunshine_min_hook STATIC IMPORTED)
set_target_properties(sunshine_min_hook PROPERTIES
  IMPORTED_LOCATION "${SUNSHINE_MINHOOK_LIBRARY}"
  INTERFACE_INCLUDE_DIRECTORIES "${SUNSHINE_MINHOOK_INCLUDE_DIR}")

# MSVC returns even this eight-byte C++ handle via a hidden member-function result
# parameter. MinGW uses a different aggregate return convention. Follow the
# explicit aggregate-return wrapper used by MinGW's native D3D12 COM headers.
# Preserve virtual slots and adapt aggregate-return getters in a generated copy.
set(SUNSHINE_RESHADE_INCLUDE_DIR "${RESHADE_SDK_DIR}/include")
if(MINGW)
  file(READ "${RESHADE_SDK_DIR}/include/reshade_api_device.hpp" reshade_device_header)
  string(REPLACE "\r\n" "\n" reshade_device_header "${reshade_device_header}")
  string(SHA256 reshade_device_hash "${reshade_device_header}")
  if(NOT reshade_device_hash STREQUAL "a716c44b6fbb064dbbb0826687728f21aa71ed45e13564e4dc1cdf36da5bdfa0")
    message(FATAL_ERROR "The MinGW ABI adapter requires the exact pinned ReShade 6.8.0 device header")
  endif()
  set(reshade_original_getter "virtual resource get_resource_from_view(resource_view view) const = 0;")
  string(REGEX MATCHALL "virtual resource get_resource_from_view\\(resource_view view\\) const = 0" reshade_getter_matches "${reshade_device_header}")
  list(LENGTH reshade_getter_matches reshade_getter_count)
  if(NOT reshade_getter_count EQUAL 1)
    message(FATAL_ERROR "Expected exactly one ReShade resource-handle getter")
  endif()
  set(SUNSHINE_RESHADE_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/sdk-mingw")
  file(MAKE_DIRECTORY "${SUNSHINE_RESHADE_INCLUDE_DIR}")
  file(GLOB reshade_sdk_headers "${RESHADE_SDK_DIR}/include/*.hpp")
  foreach(reshade_sdk_header IN LISTS reshade_sdk_headers)
    get_filename_component(reshade_sdk_header_name "${reshade_sdk_header}" NAME)
    if(NOT reshade_sdk_header_name STREQUAL "reshade_api_device.hpp")
      configure_file("${reshade_sdk_header}" "${SUNSHINE_RESHADE_INCLUDE_DIR}/${reshade_sdk_header_name}" COPYONLY)
    endif()
  endforeach()
  string(REPLACE "${reshade_original_getter}"
    "virtual resource *get_resource_from_view_abi(resource *result, resource_view view) const = 0;\n\t\tresource get_resource_from_view(resource_view view) const { resource result {}; get_resource_from_view_abi(&result, view); return result; }"
    reshade_device_header "${reshade_device_header}")
  set(reshade_original_desc_getter "virtual resource_desc get_resource_desc(resource resource) const = 0;")
  string(FIND "${reshade_device_header}" "${reshade_original_desc_getter}" reshade_desc_getter_position)
  if(reshade_desc_getter_position EQUAL -1)
    message(FATAL_ERROR "Expected the pinned ReShade resource-description getter")
  endif()
  string(REPLACE "${reshade_original_desc_getter}"
    "virtual resource_desc *get_resource_desc_abi(resource_desc *result, resource resource) const = 0;\n\t\tresource_desc get_resource_desc(resource value) const { resource_desc result {}; get_resource_desc_abi(&result, value); return result; }"
    reshade_device_header "${reshade_device_header}")
  set(reshade_original_view_desc_getter "virtual resource_view_desc get_resource_view_desc(resource_view view) const = 0;")
  string(FIND "${reshade_device_header}" "${reshade_original_view_desc_getter}" reshade_view_desc_position)
  if(reshade_view_desc_position EQUAL -1)
    message(FATAL_ERROR "Expected the pinned ReShade resource-view-description getter")
  endif()
  string(REPLACE "${reshade_original_view_desc_getter}"
    "virtual resource_view_desc *get_resource_view_desc_abi(resource_view_desc *result, resource_view view) const = 0;\n\t\tresource_view_desc get_resource_view_desc(resource_view value) const { resource_view_desc result {}; get_resource_view_desc_abi(&result, value); return result; }"
    reshade_device_header "${reshade_device_header}")
  set(reshade_adapted_device "${SUNSHINE_RESHADE_INCLUDE_DIR}/reshade_api_device.hpp")
  set(reshade_previous_device "")
  if(EXISTS "${reshade_adapted_device}")
    file(READ "${reshade_adapted_device}" reshade_previous_device)
  endif()
  if(NOT reshade_previous_device STREQUAL reshade_device_header)
    file(WRITE "${reshade_adapted_device}" "${reshade_device_header}")
  endif()
endif()

option(SUNSHINE_SBS_RUNTIME_TESTS "Build a distinct TEST ONLY add-on with controlled foreground observation" OFF)
include(CTest)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/game3d_native.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SHARED_UI_PIN_OWNER}")
configure_file(game3d_shader_source.h.in "${CMAKE_CURRENT_BINARY_DIR}/game3d_shader_source.h" @ONLY)

# The add-on's production sources, listed once (README, Test builds). A view
# compiles them once with one set of test seam defines: an OBJECT library that
# an add-on DLL links whole, and <view>_archive, the same objects as a static
# library from which an executable links only what it uses. The seam defines
# are public, so that every file of a binary sees the same view.
set(sunshine_game3d_core_libraries d3d11 d3d12 dxgi dxguid d3dcompiler sunshine_min_hook version sunshine_game3d_diagnostics
  sunshine_game3d_ui_policy)
set(sunshine_game3d_core_sources exporter.cpp exporter/export_source.cpp exporter/present_diagnostics.cpp
  exporter/scene_placement.cpp exporter/ui_status.cpp game3d_depth_input.cpp hook_host.cpp
  game3d_ui_input_provider.cpp game3d_debug_dump.cpp game3d_ui_layer.cpp game3d_ui_capture.cpp game3d_renderer.cpp
  game3d_ui_decision.cpp overlay_compositor.cpp depth_addon.cpp game3d_controls.cpp depth_content_sampler.cpp
  streamline_camera_probe.cpp addon_config.cpp game3d_ui_mask.cpp streamline_camera_data.cpp
  streamline_depth_capture.cpp streamline_native_observer.cpp streamline_depth_provider.cpp depth_output.cpp
  upscaler_call_trace.cpp ngx_hooks.cpp ngx_depth_source.cpp)
function(sunshine_game3d_core_view view)
  cmake_parse_arguments(PARSE_ARGV 1 sunshine_view "" "" "SEAMS;EXCLUDE")
  set(view_sources ${sunshine_game3d_core_sources})
  # The frame record exists only in a view with its seam (game3d_frame_record.h).
  if(SUNSHINE_GAME3D_FRAME_RECORD IN_LIST sunshine_view_SEAMS)
    list(APPEND view_sources game3d_frame_record.cpp)
  endif()
  if(sunshine_view_EXCLUDE)
    list(REMOVE_ITEM view_sources ${sunshine_view_EXCLUDE})
  endif()
  add_library(${view} OBJECT ${view_sources})
  add_library(${view}_archive STATIC $<TARGET_OBJECTS:${view}>)
  foreach(view_target IN ITEMS ${view} ${view}_archive)
    target_compile_features(${view_target} PUBLIC cxx_std_17)
    target_include_directories(${view_target} SYSTEM PUBLIC "${SUNSHINE_RESHADE_INCLUDE_DIR}" "${RESHADE_IMGUI_DIR}")
    target_include_directories(${view_target} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../.." "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_definitions(${view_target} PUBLIC ${sunshine_view_SEAMS})
    target_link_libraries(${view_target} PUBLIC ${sunshine_game3d_core_libraries})
  endforeach()
  target_compile_definitions(${view} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  if(MINGW)
    target_compile_options(${view} PRIVATE -Wall -Wextra -Wno-attributes)
  elseif(MSVC)
    target_compile_options(${view} PRIVATE /W4 /EHsc)
  endif()
endfunction()
# The shipping view: the add-on, and the tests that need no seam.
sunshine_game3d_core_view(sunshine_game3d_core)
if(BUILD_TESTING OR SUNSHINE_SBS_RUNTIME_TESTS)
  # The runtime test view: the test add-on, the exporter tests and the native
  # runtime tests. Beside the shipping code it carries the test add-on's hooks,
  # the renderer's background-build hooks (test_game3d_renderer_build.h), the
  # test clock's seams (SUNSHINE_GAME3D_TEST_CLOCK: the virtual game clock,
  # game3d_clock.h, and the pool work count behind SunshineGame3DTestQuiesce,
  # game3d_pool_submit.h), all inert until a fixture sets them (the add-on
  # lifecycle fixture's mid-build device destruction; a fixture that engages
  # the clock after its setup), and the frame record behind
  # SunshineGame3DTestFrameRecord (SUNSHINE_GAME3D_FRAME_RECORD), which the
  # shipped add-on never writes. Only the foreground window replaces shipping
  # code: it is the one a fixture names, and none until then (exporter.cpp).
  # A seam that adds a hook belongs here.
  sunshine_game3d_core_view(sunshine_game3d_core_runtime_test SEAMS SUNSHINE_SBS_RUNTIME_TEST_ADDON SUNSHINE_GAME3D_RENDERER_TEST SUNSHINE_GAME3D_TEST_CLOCK
    SUNSHINE_GAME3D_FRAME_RECORD)
endif()
set(sunshine_addon_targets SunshineSBS)
if(SUNSHINE_SBS_RUNTIME_TESTS)
  list(APPEND sunshine_addon_targets SunshineSBSTest)
endif()
foreach(sunshine_addon_target IN LISTS sunshine_addon_targets)
  add_library(${sunshine_addon_target} SHARED)
  # Also listed directly, which keeps the DLL's link order: version.dll's
  # import thunks stay ahead of the diagnostics library's code.
  target_link_libraries(${sunshine_addon_target} PRIVATE ${sunshine_game3d_core_libraries})
  set_target_properties(${sunshine_addon_target} PROPERTIES PREFIX "" SUFFIX ".addon64")
  if(MINGW)
    target_link_options(${sunshine_addon_target} PRIVATE -static)
  endif()
endforeach()
target_link_libraries(SunshineSBS PRIVATE sunshine_game3d_core)

# One production DLL owns scene-depth selection, stereo sharing and the overlay.
configure_file(install.ps1 "${CMAKE_CURRENT_BINARY_DIR}/install.ps1" COPYONLY)
configure_file(install-runtime.ps1 "${CMAKE_CURRENT_BINARY_DIR}/install-runtime.ps1" COPYONLY)
add_custom_target(Sunshine3DPackage ALL
  COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/package"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SunshineSBS>" "${CMAKE_CURRENT_BINARY_DIR}/package/SunshineSBS.addon64"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_BINARY_DIR}/SunshineSBS-LICENSES.txt" "${CMAKE_CURRENT_BINARY_DIR}/package/SunshineSBS-LICENSES.txt"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/install.ps1" "${CMAKE_CURRENT_BINARY_DIR}/package/install.ps1"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/install-runtime.ps1" "${CMAKE_CURRENT_BINARY_DIR}/package/install-runtime.ps1"
  COMMAND ${CMAKE_COMMAND} -E rm -f "${CMAKE_CURRENT_BINARY_DIR}/package/Shaders/SunshineDepth3D.fx"
  DEPENDS SunshineSBS
  COMMENT "Staging one production Sunshine 3D add-on and its installer")
# The test add-on's exports, which reach depth_addon.cpp's and the probe's
# internals through their test-access headers, and the game clock's. They run
# in the game process as add-on code, so the clock domain guard scans them too.
set(sunshine_test_addon_sources test_depth_addon_exports.cpp test_streamline_camera_probe_exports.cpp test_addon_lifetime_exports.cpp test_game3d_clock_exports.cpp)
if(SUNSHINE_SBS_RUNTIME_TESTS)
  target_sources(SunshineSBSTest PRIVATE ${sunshine_test_addon_sources})
  target_compile_definitions(SunshineSBSTest PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  if(MINGW)
    target_compile_options(SunshineSBSTest PRIVATE -Wall -Wextra -Wno-attributes)
  elseif(MSVC)
    target_compile_options(SunshineSBSTest PRIVATE /W4 /EHsc)
  endif()
  target_link_libraries(SunshineSBSTest PRIVATE sunshine_game3d_core_runtime_test)
endif()

add_executable(replay_game3d_dump replay_game3d_dump.cpp)
target_link_libraries(replay_game3d_dump PRIVATE sunshine_game3d_core_archive nlohmann_json::nlohmann_json user32)
if(MINGW)
  target_link_options(replay_game3d_dump PRIVATE -static)
endif()
add_executable(ui_detection_replay ui_detection_replay.cpp)
target_compile_features(ui_detection_replay PRIVATE cxx_std_17)
target_link_libraries(ui_detection_replay PRIVATE sunshine_game3d_ui_policy nlohmann_json::nlohmann_json d3d11 d3dcompiler)
if(MINGW)
  target_link_options(ui_detection_replay PRIVATE -static)
endif()
if(BUILD_TESTING)
  # Records every MinHook hook a test binary's add-on code creates
  # (test_minhook_ledger.h): MinGW's linker routes MH_CreateHook through it.
  function(sunshine_minhook_ledger target)
    if(MINGW)
      target_compile_definitions(${target} PRIVATE SUNSHINE_MINHOOK_LEDGER)
      target_link_options(${target} PRIVATE -Wl,--wrap=MH_CreateHook)
    endif()
  endfunction()
  # The probe view: the Streamline probe, NGX call trace and native observer
  # seams, and the test clock's (inert until a fixture engages it:
  # sunshine_view_clock). It stays apart from the runtime test view because two
  # of its seams replace production code: the call trace's tests stand in for
  # the capture owner (SUNSHINE_UPSCALER_TRACE_TEST), and log lines are written
  # without the queue (SUNSHINE_SYNCHRONOUS_LOG). It leaves out the sources that
  # none of its tests links.
  sunshine_game3d_core_view(sunshine_game3d_core_probe_test SEAMS SUNSHINE_STREAMLINE_PROBE_TEST
    SUNSHINE_UPSCALER_TRACE_TEST SUNSHINE_SYNCHRONOUS_LOG SUNSHINE_STREAMLINE_NATIVE_OBSERVER_TEST SUNSHINE_GAME3D_TEST_CLOCK
    EXCLUDE exporter.cpp exporter/export_source.cpp exporter/present_diagnostics.cpp exporter/scene_placement.cpp
    exporter/ui_status.cpp game3d_depth_input.cpp game3d_debug_dump.cpp overlay_compositor.cpp depth_addon.cpp
    game3d_controls.cpp depth_content_sampler.cpp streamline_depth_provider.cpp depth_output.cpp)
  # An in-process fixture: an executable that links a view with the test
  # clock's seam runs the add-on's code itself, so it exports the test
  # add-on's clock exports and barrier, and test_game3d_clock.h binds the
  # executable as it binds the test add-on (README, Test builds).
  function(sunshine_view_clock target)
    target_sources(${target} PRIVATE test_game3d_clock_exports.cpp test_game3d_view_quiesce.cpp)
  endfunction()
  # The capture owner's white-box regressions, which the probe and
  # diagnostic-texture tests run.
  add_library(reshade_depth_capture_regressions STATIC test_streamline_depth_capture.cpp)
  target_compile_definitions(reshade_depth_capture_regressions PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_depth_capture_regressions PUBLIC sunshine_game3d_core_probe_test_archive)

  add_executable(reshade_game3d_ui_mask_tests test_game3d_ui_mask.cpp)
  target_compile_definitions(reshade_game3d_ui_mask_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_game3d_ui_mask_tests PRIVATE sunshine_game3d_core_archive)
  if(MINGW)
    target_link_options(reshade_game3d_ui_mask_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_ui_mask COMMAND reshade_game3d_ui_mask_tests)
  set_tests_properties(reshade_game3d_ui_mask PROPERTIES TIMEOUT 15)
  add_executable(reshade_game3d_replay_package_tests test_game3d_replay_package.cpp)
  target_compile_features(reshade_game3d_replay_package_tests PRIVATE cxx_std_17)
  target_link_libraries(reshade_game3d_replay_package_tests PRIVATE nlohmann_json::nlohmann_json)
  if(MINGW)
    target_link_options(reshade_game3d_replay_package_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_replay_package COMMAND reshade_game3d_replay_package_tests)
  set_tests_properties(reshade_game3d_replay_package PROPERTIES TIMEOUT 15)
  add_executable(reshade_game3d_diagnostic_metadata_tests test_game3d_diagnostic_metadata.cpp)
  target_link_libraries(reshade_game3d_diagnostic_metadata_tests PRIVATE sunshine_game3d_diagnostics)
  if(MINGW)
    target_link_options(reshade_game3d_diagnostic_metadata_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_diagnostic_metadata COMMAND reshade_game3d_diagnostic_metadata_tests)
  set_tests_properties(reshade_game3d_diagnostic_metadata PROPERTIES TIMEOUT 15)
  # The probe view, whose test clock plays the capture's 250 ms completion
  # deadline in game time.
  add_executable(reshade_game3d_ui_capture_tests test_game3d_ui_capture.cpp)
  target_compile_definitions(reshade_game3d_ui_capture_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_game3d_ui_capture_tests PRIVATE sunshine_game3d_core_probe_test_archive)
  sunshine_view_clock(reshade_game3d_ui_capture_tests)
  if(MINGW)
    target_link_options(reshade_game3d_ui_capture_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_ui_capture COMMAND reshade_game3d_ui_capture_tests)
  set_tests_properties(reshade_game3d_ui_capture PROPERTIES TIMEOUT 15)
  add_executable(reshade_game3d_native_shader_test test_game3d_native_shader.cpp)
  target_compile_features(reshade_game3d_native_shader_test PRIVATE cxx_std_17)
  target_link_libraries(reshade_game3d_native_shader_test PRIVATE d3dcompiler dxguid)
  if(MINGW)
    target_link_options(reshade_game3d_native_shader_test PRIVATE -static)
  endif()
  foreach(policy IN ITEMS depth_jitter scene_gain contrast_zero provided_raw_scene camera_sample_binding
    raw_scene_policy raw_scene_pool depth_capture_policy depth_probe_policy automatic_scene_transition
    matched_disparity diagnostic_log_gate observation_loss_journal observer_snapshot projection_depth_scale
    projection_depth_controller depth_ready_uniform_cache depth_presentation_stats game3d_alpha_auto
    game3d_ui_sequence game3d_ui_adaptive game3d_ui_qualification capture_state_policy game3d_vram scene_depth_source
    freshness api_contract proven_state queue_order game3d_continuity fixture_files)
    add_executable(reshade_${policy}_tests test_${policy}.cpp)
    target_compile_features(reshade_${policy}_tests PRIVATE cxx_std_17)
    target_link_libraries(reshade_${policy}_tests PRIVATE sunshine_game3d_ui_policy)
    if(MINGW)
      target_link_options(reshade_${policy}_tests PRIVATE -static)
    endif()
    add_test(NAME reshade_${policy} COMMAND reshade_${policy}_tests)
    set_tests_properties(reshade_${policy} PROPERTIES TIMEOUT 15)
  endforeach()
  # It also pins the acceptance ledger's unexercised edges (README, Characterization tests).
  set_tests_properties(reshade_game3d_alpha_auto PROPERTIES LABELS "characterization")
  # The legacy source id of each source key (README, Characterization tests).
  set_tests_properties(reshade_scene_depth_source PROPERTIES LABELS "characterization")
  # Each named time limit's value and edges (README, Characterization tests).
  set_tests_properties(reshade_freshness PROPERTIES LABELS "characterization")
  # Each API's declaration-to-contract mapping (README, Characterization tests).
  set_tests_properties(reshade_api_contract PROPERTIES LABELS "characterization")
  # The game clock's test branch (game3d_clock.h), compiled with the clock seam
  # of the test add-on's view (README, Test builds).
  add_executable(reshade_game3d_clock_tests test_game3d_clock.cpp)
  target_compile_features(reshade_game3d_clock_tests PRIVATE cxx_std_17)
  target_compile_definitions(reshade_game3d_clock_tests PRIVATE SUNSHINE_GAME3D_TEST_CLOCK WIN32_LEAN_AND_MEAN NOMINMAX)
  if(MINGW)
    target_link_options(reshade_game3d_clock_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_clock COMMAND reshade_game3d_clock_tests)
  set_tests_properties(reshade_game3d_clock PROPERTIES TIMEOUT 15)
  # The fixtures' side of that clock (test_game3d_clock.h) against stand-in
  # add-on exports over the same test branch, with CPU fences for its rings.
  add_executable(reshade_game3d_fixture_clock_tests test_game3d_fixture_clock.cpp)
  target_compile_features(reshade_game3d_fixture_clock_tests PRIVATE cxx_std_17)
  target_compile_definitions(reshade_game3d_fixture_clock_tests PRIVATE SUNSHINE_GAME3D_TEST_CLOCK WIN32_LEAN_AND_MEAN NOMINMAX)
  if(MINGW)
    target_link_options(reshade_game3d_fixture_clock_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_fixture_clock COMMAND reshade_game3d_fixture_clock_tests)
  set_tests_properties(reshade_game3d_fixture_clock PROPERTIES TIMEOUT 30)
  # Every clock read and thread-pool submission of the add-on's sources, the
  # test add-on's own included, has a stated domain; game time is read only
  # through game3d_clock.h.
  list(JOIN sunshine_test_addon_sources "|" sunshine_test_addon_source_list)
  add_test(NAME reshade_clock_domains COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DTEST_ADDON_SOURCES=${sunshine_test_addon_source_list}" -P "${CMAKE_CURRENT_SOURCE_DIR}/check_clock_domains.cmake")
  set_tests_properties(reshade_clock_domains PROPERTIES TIMEOUT 60)
  # The Python tools' tests need a Python 3 interpreter and are not registered
  # without one. Those of the dump reader and the UI discovery also need numpy
  # and Pillow, and CTest reports them as skipped where these are missing.
  find_package(Python3 3.9 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    foreach(python_test IN ITEMS game3d_log_report game3d_log_report_golden generate_ui_pin_band inspect_game3d_dump game3d_ui_discovery)
      add_test(NAME reshade_${python_test} COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_${python_test}.py")
      set_tests_properties(reshade_${python_test} PROPERTIES TIMEOUT 60 ENVIRONMENT PYTHONUTF8=1)
    endforeach()
    set_tests_properties(reshade_inspect_game3d_dump reshade_game3d_ui_discovery PROPERTIES
      SKIP_REGULAR_EXPRESSION "No module named '(numpy|PIL)'")
    # The dump preview CLI end to end on small packages. The host build owns the
    # shipped preview_game3d_dump; this test copy compiles the same two sources.
    add_executable(reshade_preview_game3d_dump_tool preview_game3d_dump.cpp
      "${CMAKE_CURRENT_SOURCE_DIR}/../../src/platform/windows/game3d_debug_preview.cpp")
    target_compile_features(reshade_preview_game3d_dump_tool PRIVATE cxx_std_23)
    target_include_directories(reshade_preview_game3d_dump_tool PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../..")
    target_link_libraries(reshade_preview_game3d_dump_tool PRIVATE nlohmann_json::nlohmann_json z)
    if(MINGW)
      target_link_options(reshade_preview_game3d_dump_tool PRIVATE -static)
    endif()
    add_test(NAME reshade_preview_game3d_dump COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/test_preview_game3d_dump.py"
      --executable "$<TARGET_FILE:reshade_preview_game3d_dump_tool>")
    set_tests_properties(reshade_preview_game3d_dump PROPERTIES TIMEOUT 60 ENVIRONMENT PYTHONUTF8=1)
  else()
    message(STATUS "No Python 3.9 interpreter: the tests of the Python tools are not registered")
  endif()

  # The API contract matrix (README, API contract matrix): the oracle's
  # headers must stay free of the add-on, and its generated Streamline survey
  # tables must match the survey wherever one is present.
  add_test(NAME reshade_contract_oracle_independence COMMAND "${CMAKE_COMMAND}"
    "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}" "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/contract_oracle_independence"
    "-DCOMPILER=${CMAKE_CXX_COMPILER}" "-DCOMPILER_FRONTEND=${CMAKE_CXX_COMPILER_FRONTEND_VARIANT}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_game3d_api_contract_independence.cmake")
  set_tests_properties(reshade_contract_oracle_independence PROPERTIES TIMEOUT 60 LABELS "contract")
  # The survey is a research artifact kept under the main checkout's build tree
  # (sl-abi-survey: downloaded release headers and their interposer DLLs'
  # version resources); no target produces it and the repository cannot
  # recreate it. A worktree reaches it through its common git directory.
  execute_process(COMMAND git rev-parse --path-format=absolute --git-common-dir WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE sunshine_git_common_dir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  set(sunshine_main_checkout "${CMAKE_CURRENT_SOURCE_DIR}/../..")
  if(sunshine_git_common_dir MATCHES "/\\.git$")
    get_filename_component(sunshine_main_checkout "${sunshine_git_common_dir}" DIRECTORY)
  endif()
  set(SUNSHINE_SL_ABI_SURVEY_DIR "${sunshine_main_checkout}/cmake-build-relwithdebinfo/sl-abi-survey" CACHE PATH
    "Streamline ABI survey that reshade_contract_sl_survey_tables compares test_sl_survey_tables.generated.h with")
  if(IS_DIRECTORY "${SUNSHINE_SL_ABI_SURVEY_DIR}")
    add_test(NAME reshade_contract_sl_survey_tables COMMAND "${CMAKE_COMMAND}" "-DSURVEY_DIR=${SUNSHINE_SL_ABI_SURVEY_DIR}"
      "-DCHECK=${CMAKE_CURRENT_SOURCE_DIR}/test_sl_survey_tables.generated.h"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/contract_sl_survey_tables.cmake")
    set_tests_properties(reshade_contract_sl_survey_tables PROPERTIES TIMEOUT 60 LABELS "contract")
  else()
    message(STATUS "reshade_contract_sl_survey_tables skipped: no Streamline ABI survey at ${SUNSHINE_SL_ABI_SURVEY_DIR}")
  endif()

  add_executable(reshade_display_depth_cache_tests test_display_depth_cache.cpp)
  target_compile_features(reshade_display_depth_cache_tests PRIVATE cxx_std_17)
  target_compile_definitions(reshade_display_depth_cache_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_include_directories(reshade_display_depth_cache_tests SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
  # frame_generation_retained reads the capture owner's FG retirement.
  target_link_libraries(reshade_display_depth_cache_tests PRIVATE sunshine_game3d_core_archive)
  if(MINGW)
    target_link_options(reshade_display_depth_cache_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_display_depth_cache COMMAND reshade_display_depth_cache_tests)
  set_tests_properties(reshade_display_depth_cache PROPERTIES TIMEOUT 15)

  add_executable(reshade_streamline_native_observer_tests test_streamline_native_observer.cpp)
  target_compile_definitions(reshade_streamline_native_observer_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_streamline_native_observer_tests PRIVATE sunshine_game3d_core_probe_test_archive)
  if(MINGW)
    target_link_options(reshade_streamline_native_observer_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_streamline_native_observer COMMAND reshade_streamline_native_observer_tests)
  set_tests_properties(reshade_streamline_native_observer PROPERTIES TIMEOUT 20)

  # The capture lock's wait counter on CPU threads (README, Characterization tests).
  add_executable(reshade_capture_lock_tests test_capture_lock.cpp)
  target_compile_definitions(reshade_capture_lock_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_capture_lock_tests PRIVATE sunshine_game3d_core_probe_test_archive)
  if(MINGW)
    target_link_options(reshade_capture_lock_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_capture_lock COMMAND reshade_capture_lock_tests)
  set_tests_properties(reshade_capture_lock PROPERTIES TIMEOUT 30)

  add_executable(reshade_streamline_v1_resource_state_tests test_streamline_v1_resource_state.cpp)
  target_compile_features(reshade_streamline_v1_resource_state_tests PRIVATE cxx_std_17)
  target_compile_definitions(reshade_streamline_v1_resource_state_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_streamline_v1_resource_state_tests PRIVATE dxguid)
  if(MINGW)
    target_link_options(reshade_streamline_v1_resource_state_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_streamline_v1_resource_state COMMAND reshade_streamline_v1_resource_state_tests)
  set_tests_properties(reshade_streamline_v1_resource_state PROPERTIES TIMEOUT 15)

  add_executable(reshade_game3d_controls_tests test_game3d_controls.cpp)
  target_compile_features(reshade_game3d_controls_tests PRIVATE cxx_std_17)
  target_link_libraries(reshade_game3d_controls_tests PRIVATE sunshine_game3d_ui_policy)
  if(MINGW)
    target_link_options(reshade_game3d_controls_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_controls COMMAND reshade_game3d_controls_tests)
  set_tests_properties(reshade_game3d_controls PROPERTIES TIMEOUT 15)
  add_executable(reshade_game3d_ui_layer_tests test_game3d_ui_layer.cpp)
  # The detection contract check reads the shader source in place.
  target_compile_definitions(reshade_game3d_ui_layer_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
    SUNSHINE_GAME3D_NATIVE_HLSL="${CMAKE_CURRENT_SOURCE_DIR}/game3d_native.hlsl")
  target_link_libraries(reshade_game3d_ui_layer_tests PRIVATE sunshine_game3d_core_archive)
  if(MINGW)
    target_link_options(reshade_game3d_ui_layer_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_ui_layer COMMAND reshade_game3d_ui_layer_tests)
  set_tests_properties(reshade_game3d_ui_layer PROPERTIES TIMEOUT 15)
  # The S1 selection contract: the real detection reduce on a D3D11 device
  # (WARP when no hardware adapter) against ui_selection::decide.
  add_executable(reshade_game3d_ui_selection_contract_tests test_game3d_ui_selection_contract.cpp)
  target_compile_features(reshade_game3d_ui_selection_contract_tests PRIVATE cxx_std_17)
  target_compile_definitions(reshade_game3d_ui_selection_contract_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
    SUNSHINE_GAME3D_NATIVE_HLSL="${CMAKE_CURRENT_SOURCE_DIR}/game3d_native.hlsl")
  target_link_libraries(reshade_game3d_ui_selection_contract_tests PRIVATE d3d11 d3dcompiler)
  if(MINGW)
    target_link_options(reshade_game3d_ui_selection_contract_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_ui_selection_contract COMMAND reshade_game3d_ui_selection_contract_tests)
  set_tests_properties(reshade_game3d_ui_selection_contract PROPERTIES TIMEOUT 60)
  add_executable(reshade_game3d_shader_cache_tests test_game3d_shader_cache.cpp)
  target_compile_features(reshade_game3d_shader_cache_tests PRIVATE cxx_std_17)
  target_include_directories(reshade_game3d_shader_cache_tests SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
  target_include_directories(reshade_game3d_shader_cache_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_definitions(reshade_game3d_shader_cache_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX SUNSHINE_SYNCHRONOUS_LOG)
  target_link_libraries(reshade_game3d_shader_cache_tests PRIVATE d3dcompiler bcrypt)
  if(MINGW)
    target_link_options(reshade_game3d_shader_cache_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_shader_cache COMMAND reshade_game3d_shader_cache_tests)
  set_tests_properties(reshade_game3d_shader_cache PROPERTIES TIMEOUT 30)
  add_executable(reshade_streamline_camera_data_tests test_streamline_camera_data.cpp)
  target_link_libraries(reshade_streamline_camera_data_tests PRIVATE sunshine_game3d_core_archive)
  if(MINGW)
    target_link_options(reshade_streamline_camera_data_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_streamline_camera_data COMMAND reshade_streamline_camera_data_tests)
  set_tests_properties(reshade_streamline_camera_data PROPERTIES TIMEOUT 15)

  # The API contract matrix's pure and hook layers link exactly the probe
  # tests' view of the production sources (README, API contract matrix).
  add_executable(reshade_streamline_camera_probe_tests test_streamline_camera_probe.cpp)
  target_link_libraries(reshade_streamline_camera_probe_tests PRIVATE reshade_depth_capture_regressions)
  sunshine_minhook_ledger(reshade_streamline_camera_probe_tests)
  sunshine_view_clock(reshade_streamline_camera_probe_tests)
  add_executable(reshade_contract_matrix_cpu_tests test_game3d_api_contract_cpu.cpp)
  foreach(probe_target IN ITEMS reshade_streamline_camera_probe_tests reshade_contract_matrix_cpu_tests)
    target_compile_definitions(${probe_target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(${probe_target} PRIVATE sunshine_game3d_core_probe_test_archive)
    if(MINGW)
      target_link_options(${probe_target} PRIVATE -static)
    endif()
  endforeach()
  add_test(NAME reshade_streamline_camera_probe COMMAND reshade_streamline_camera_probe_tests)
  # A hang bound: about 15 s of CPU work, which a loaded machine stretches
  # past 20 s (8 timeouts in 50 loops beside other GPU and CPU runs).
  set_tests_properties(reshade_streamline_camera_probe PROPERTIES TIMEOUT 60)
  add_test(NAME reshade_contract_matrix_cpu COMMAND reshade_contract_matrix_cpu_tests)
  set_tests_properties(reshade_contract_matrix_cpu PROPERTIES TIMEOUT 60 LABELS "contract;cpu")

  add_executable(reshade_upscaler_call_trace_tests test_upscaler_call_trace.cpp)
  target_compile_definitions(reshade_upscaler_call_trace_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_upscaler_call_trace_tests PRIVATE sunshine_game3d_core_probe_test_archive)
  sunshine_minhook_ledger(reshade_upscaler_call_trace_tests)
  sunshine_view_clock(reshade_upscaler_call_trace_tests)
  if(MINGW)
    target_link_options(reshade_upscaler_call_trace_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_upscaler_call_trace COMMAND reshade_upscaler_call_trace_tests)
  set_tests_properties(reshade_upscaler_call_trace PROPERTIES TIMEOUT 30 LABELS "characterization")

  # Today's behaviour of the selection seams the contract matrix does not
  # cover (README, Characterization tests).
  add_executable(reshade_seam_characterization_tests test_game3d_seam_characterization.cpp)
  target_compile_definitions(reshade_seam_characterization_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_seam_characterization_tests PRIVATE sunshine_game3d_core_probe_test_archive)
  sunshine_view_clock(reshade_seam_characterization_tests)
  if(MINGW)
    target_link_options(reshade_seam_characterization_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_seam_characterization COMMAND reshade_seam_characterization_tests)
  set_tests_properties(reshade_seam_characterization PROPERTIES TIMEOUT 30 LABELS "characterization")
  # The shipping add-on's installed hook set: its ReShade events, overlay and
  # MinHook hooks (README, Characterization tests).
  add_executable(reshade_game3d_hook_set_tests test_game3d_hook_set.cpp)
  target_compile_definitions(reshade_game3d_hook_set_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_game3d_hook_set_tests PRIVATE sunshine_game3d_core_archive)
  sunshine_minhook_ledger(reshade_game3d_hook_set_tests)
  if(MINGW)
    target_link_options(reshade_game3d_hook_set_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_game3d_hook_set COMMAND reshade_game3d_hook_set_tests)
  set_tests_properties(reshade_game3d_hook_set PROPERTIES TIMEOUT 30 LABELS "characterization")
  # The API depth provider's status lines against their goldens (README,
  # Characterization tests).
  add_executable(reshade_provider_log_lines_tests test_provider_log_lines.cpp)
  target_compile_definitions(reshade_provider_log_lines_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_provider_log_lines_tests PRIVATE sunshine_game3d_core_archive)
  if(MINGW)
    target_link_options(reshade_provider_log_lines_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_provider_log_lines COMMAND reshade_provider_log_lines_tests
    "${CMAKE_CURRENT_SOURCE_DIR}/provider_log_goldens/status_lines.txt")
  set_tests_properties(reshade_provider_log_lines PROPERTIES TIMEOUT 15 LABELS "characterization")

  add_executable(reshade_depth_orientation_tests test_depth_orientation.cpp)
  target_compile_features(reshade_depth_orientation_tests PRIVATE cxx_std_17)
  if(MINGW)
    target_link_options(reshade_depth_orientation_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_depth_orientation COMMAND reshade_depth_orientation_tests)
  set_tests_properties(reshade_depth_orientation PROPERTIES TIMEOUT 15)
  add_executable(reshade_depth_selection_tests test_depth_selection.cpp)
  target_compile_features(reshade_depth_selection_tests PRIVATE cxx_std_17)
  if(MINGW)
    target_link_options(reshade_depth_selection_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_depth_selection_policy COMMAND reshade_depth_selection_tests)
  set_tests_properties(reshade_depth_selection_policy PROPERTIES TIMEOUT 15)
  if(SUNSHINE_SBS_RUNTIME_TESTS)
    add_executable(reshade_depth_selection_snapshot_tests test_depth_selection_snapshot.cpp)
    target_compile_features(reshade_depth_selection_snapshot_tests PRIVATE cxx_std_17)
    target_compile_definitions(reshade_depth_selection_snapshot_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    if(MINGW)
      target_link_options(reshade_depth_selection_snapshot_tests PRIVATE -static)
    endif()
    add_dependencies(reshade_depth_selection_snapshot_tests SunshineSBSTest)
    add_test(NAME reshade_depth_selection_snapshot COMMAND reshade_depth_selection_snapshot_tests "$<TARGET_FILE:SunshineSBSTest>")
    set_tests_properties(reshade_depth_selection_snapshot PROPERTIES TIMEOUT 30)
  endif()
  # The shipping add-on exports only ReShade's add-on entry points; test entry
  # points, the contract matrix's structured refusal query among them, exist
  # only in the test add-on (README, API contract matrix).
  add_executable(reshade_addon_exports_tests test_addon_exports.cpp)
  target_compile_features(reshade_addon_exports_tests PRIVATE cxx_std_17)
  target_compile_definitions(reshade_addon_exports_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  if(MINGW)
    target_link_options(reshade_addon_exports_tests PRIVATE -static)
  endif()
  set(sunshine_addon_export_files "$<TARGET_FILE:SunshineSBS>")
  if(SUNSHINE_SBS_RUNTIME_TESTS)
    list(APPEND sunshine_addon_export_files "$<TARGET_FILE:SunshineSBSTest>")
  endif()
  add_dependencies(reshade_addon_exports_tests ${sunshine_addon_targets})
  add_test(NAME reshade_addon_exports COMMAND reshade_addon_exports_tests ${sunshine_addon_export_files})
  set_tests_properties(reshade_addon_exports PROPERTIES TIMEOUT 15 LABELS "contract")
  # With the probe's refusal recorders, which the runtime test view calls.
  add_executable(reshade_exporter_tests test_exporter.cpp test_streamline_camera_probe_exports.cpp)
  target_compile_definitions(reshade_exporter_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(reshade_exporter_tests PRIVATE sunshine_game3d_core_runtime_test_archive)
  if(MINGW)
    target_link_options(reshade_exporter_tests PRIVATE -static)
  endif()
  add_test(NAME reshade_exporter_lifecycle COMMAND reshade_exporter_tests)
  set_tests_properties(reshade_exporter_lifecycle PROPERTIES TIMEOUT 60)

  # install.ps1 on isolated fixture folders, in Windows PowerShell 5.1 as users run it; it never
  # starts a game or loads ReShade. The script refuses an output folder that already exists.
  find_program(SUNSHINE_WINDOWS_POWERSHELL powershell.exe
    PATHS "$ENV{SystemRoot}/System32/WindowsPowerShell/v1.0" NO_DEFAULT_PATH REQUIRED)
  set(install_test_output "${CMAKE_CURRENT_BINARY_DIR}/install_test")
  add_test(NAME reshade_install_output COMMAND "${CMAKE_COMMAND}" -E rm -rf "${install_test_output}")
  set_tests_properties(reshade_install_output PROPERTIES FIXTURES_SETUP install_test_output)
  add_test(NAME reshade_install COMMAND "${SUNSHINE_WINDOWS_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass
    -File "${CMAKE_CURRENT_SOURCE_DIR}/test_install.ps1"
    -PackageDirectory "${CMAKE_CURRENT_BINARY_DIR}/package" -OutputDirectory "${install_test_output}")
  set_tests_properties(reshade_install PROPERTIES FIXTURES_REQUIRED install_test_output TIMEOUT 300)
  # install-runtime.ps1 the same way, on the official setup it pins, which is never run. It skips (77)
  # without that file or Pester 3 or 4.
  set(SUNSHINE_GAME3D_RESHADE_SETUP "" CACHE FILEPATH
    "Official ReShade setup that install-runtime.ps1 pins, for its tests; empty for the copy in its download cache")
  add_test(NAME reshade_install_runtime COMMAND "${SUNSHINE_WINDOWS_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass
    -File "${CMAKE_CURRENT_SOURCE_DIR}/test_install_runtime.ps1" -Run -SetupArchive "${SUNSHINE_GAME3D_RESHADE_SETUP}")
  set_tests_properties(reshade_install_runtime PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)

  # The programs that need an official ReShade or open a synthetic window run only as
  # the GPU tests at the end of this file.
  add_executable(reshade_runtime_test test_runtime.cpp)
  target_compile_features(reshade_runtime_test PRIVATE cxx_std_17)
  target_include_directories(reshade_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
  target_include_directories(reshade_runtime_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../..")
  target_link_libraries(reshade_runtime_test PRIVATE dxguid user32 d3d12 dxgi)
  if(MINGW)
    target_link_options(reshade_runtime_test PRIVATE -static)
  endif()

  add_executable(reshade_runtime_d3d12_test test_runtime_d3d12.cpp)
  target_compile_features(reshade_runtime_d3d12_test PRIVATE cxx_std_17)
  set_target_properties(reshade_runtime_d3d12_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES)
  target_include_directories(reshade_runtime_d3d12_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
  target_link_libraries(reshade_runtime_d3d12_test PRIVATE d3d12 dxgi dxguid user32)
  if(MINGW)
    target_link_options(reshade_runtime_d3d12_test PRIVATE -static)
  endif()

  if(SUNSHINE_SBS_RUNTIME_TESTS)
    # The native sampler validation compiles its production file
    # (depth_content_sampler.cpp) itself, outside every view (README, Test builds).
    add_executable(reshade_depth_sampler_d3d11_test test_depth_content_sampler_d3d11.cpp)
    target_compile_features(reshade_depth_sampler_d3d11_test PRIVATE cxx_std_17)
    target_include_directories(reshade_depth_sampler_d3d11_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_compile_definitions(reshade_depth_sampler_d3d11_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(reshade_depth_sampler_d3d11_test PRIVATE d3d11 d3d12 dxgi dxguid d3dcompiler)
    if(MINGW)
      target_link_options(reshade_depth_sampler_d3d11_test PRIVATE -static)
    endif()
    add_executable(reshade_depth_selection_runtime_test test_depth_selection_runtime.cpp)
    target_compile_features(reshade_depth_selection_runtime_test PRIVATE cxx_std_17)
    target_include_directories(reshade_depth_selection_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_depth_selection_runtime_test PRIVATE d3d12 dxgi dxguid d3dcompiler user32)
    if(MINGW)
      target_link_options(reshade_depth_selection_runtime_test PRIVATE -static)
    endif()
    add_executable(reshade_depth_selection_runtime_d3d11_test test_depth_selection_runtime_d3d11.cpp)
    target_compile_features(reshade_depth_selection_runtime_d3d11_test PRIVATE cxx_std_17)
    target_include_directories(reshade_depth_selection_runtime_d3d11_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_depth_selection_runtime_d3d11_test PRIVATE d3d11 dxgi dxguid d3dcompiler user32)
    if(MINGW)
      target_link_options(reshade_depth_selection_runtime_d3d11_test PRIVATE -static)
    endif()
    add_executable(reshade_streamline_direct_runtime_test test_streamline_direct_runtime.cpp)
    target_compile_features(reshade_streamline_direct_runtime_test PRIVATE cxx_std_17)
    target_include_directories(reshade_streamline_direct_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_streamline_direct_runtime_test PRIVATE d3d12 dxgi dxguid d3dcompiler user32)
    if(MINGW)
      target_link_options(reshade_streamline_direct_runtime_test PRIVATE -static)
    endif()
    # Exercises a real application queue dependency with bounded CPU rescue, so
    # an injected reverse wait cannot hang the test host.
    add_executable(reshade_depth_queue_cycle_test test_depth_queue_cycle.cpp)
    add_executable(reshade_diagnostic_texture_capture_test test_diagnostic_texture_capture.cpp)
    target_compile_definitions(reshade_diagnostic_texture_capture_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(reshade_diagnostic_texture_capture_test PRIVATE reshade_depth_capture_regressions)
    sunshine_view_clock(reshade_diagnostic_texture_capture_test)
    if(MINGW)
      target_link_options(reshade_diagnostic_texture_capture_test PRIVATE -static)
    endif()
    # The API contract matrix's device layer (README, API contract matrix):
    # real copies on the first hardware adapter through the diagnostic
    # fixture, which it includes and links as the diagnostic-texture test
    # does. It skips (77) without a hardware adapter or the D3D12 debug
    # layer, and holds the GPU against other device tests.
    add_executable(reshade_contract_matrix_device_tests test_game3d_api_contract_device.cpp)
    target_compile_definitions(reshade_contract_matrix_device_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(reshade_contract_matrix_device_tests PRIVATE reshade_depth_capture_regressions)
    if(MINGW)
      target_link_options(reshade_contract_matrix_device_tests PRIVATE -static)
    endif()
    add_test(NAME reshade_contract_matrix_device COMMAND reshade_contract_matrix_device_tests)
    set_tests_properties(reshade_contract_matrix_device PROPERTIES TIMEOUT 180 LABELS "contract;device" RESOURCE_LOCK gpu
      SKIP_RETURN_CODE 77)
    # The queue-order model on real queues (README, Queue order device
    # cells): the native observer's hooks on the first hardware adapter (else
    # WARP) under the debug layer, which validates every cell. It skips (77)
    # without the debug layer.
    add_executable(reshade_queue_order_device_tests test_queue_order_device.cpp)
    target_compile_definitions(reshade_queue_order_device_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(reshade_queue_order_device_tests PRIVATE sunshine_game3d_core_probe_test_archive d3d12 dxgi dxguid)
    if(MINGW)
      target_link_options(reshade_queue_order_device_tests PRIVATE -static)
    endif()
    add_test(NAME reshade_queue_order_device COMMAND reshade_queue_order_device_tests)
    set_tests_properties(reshade_queue_order_device PROPERTIES TIMEOUT 60 LABELS "device" RESOURCE_LOCK gpu SKIP_RETURN_CODE 77)
    target_compile_definitions(reshade_depth_queue_cycle_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(reshade_depth_queue_cycle_test PRIVATE sunshine_game3d_core_archive)
    if(MINGW)
      target_link_options(reshade_depth_queue_cycle_test PRIVATE -static)
    endif()

    add_executable(reshade_ngx_depth_runtime_test test_ngx_depth_runtime.cpp)
    # Synthetic Streamline interposers, one per release (README, interposer
    # fixtures), loaded only by the native provider's opt-in frame-generation
    # scenarios under their isolated output directory. Each entry is the DLL's
    # name; the release its version resource names, which production discovery
    # reads, as FILEVERSION and as text; and FRAME_TAG, or NO_FRAME_TAG where
    # the release has the same core ABI but no slSetTagForFrame export (before
    # 2.7: its global tags exercise production discovery and capture). 2.15.0
    # is newer than the survey and 3.0.0 has a major no header defines; both
    # declare what 2.14.1 does (the API contract matrix's family sl215_30).
    enable_language(RC)
    set(sunshine_sl_fixture_interposers
      "frame_generation_interposer|2,7,30,0|2.7.30.0|FRAME_TAG"
      "legacy_v2_interposer|2,6,10,0|2,6,10,0|NO_FRAME_TAG"
      "sl_v2_14_1_interposer|2,14,1,0|2,14,1,0|FRAME_TAG"
      "sl_v2_15_0_interposer|2,15,0,0|2,15,0,0|FRAME_TAG"
      "sl_v3_0_0_interposer|3,0,0,0|3,0,0,0|FRAME_TAG")
    set(sunshine_sl_fixture_interposer_targets)
    set(sunshine_sl_fixture_interposer_checks)
    foreach(fixture IN LISTS sunshine_sl_fixture_interposers)
      string(REPLACE "|" ";" fixture "${fixture}")
      list(GET fixture 0 fixture_name)
      list(GET fixture 1 fixture_version)
      list(GET fixture 2 fixture_version_text)
      list(GET fixture 3 fixture_frame_tag)
      configure_file(test_frame_generation_interposer.rc.in "${CMAKE_CURRENT_BINARY_DIR}/${fixture_name}.rc" @ONLY)
      add_library(reshade_${fixture_name} SHARED test_frame_generation_interposer.cpp "${CMAKE_CURRENT_BINARY_DIR}/${fixture_name}.rc")
      target_compile_features(reshade_${fixture_name} PRIVATE cxx_std_17)
      target_compile_definitions(reshade_${fixture_name} PRIVATE "SUNSHINE_SL_FIXTURE_VERSION=${fixture_version}")
      if(fixture_frame_tag STREQUAL "NO_FRAME_TAG")
        target_compile_definitions(reshade_${fixture_name} PRIVATE SUNSHINE_SL_FIXTURE_NO_FRAME_TAG)
      endif()
      set_target_properties(reshade_${fixture_name} PROPERTIES PREFIX "" OUTPUT_NAME "${fixture_name}")
      if(MINGW)
        target_link_options(reshade_${fixture_name} PRIVATE -static)
      endif()
      list(APPEND sunshine_sl_fixture_interposer_targets reshade_${fixture_name})
      list(APPEND sunshine_sl_fixture_interposer_checks "$<TARGET_FILE:reshade_${fixture_name}>" "${fixture_version}" "${fixture_frame_tag}")
    endforeach()
    # The interposers themselves, without a device: version resource, exports,
    # the options each release accepts and the settable results.
    add_executable(reshade_sl_fixture_interposer_tests test_sl_fixture_interposers.cpp)
    target_compile_features(reshade_sl_fixture_interposer_tests PRIVATE cxx_std_17)
    target_link_libraries(reshade_sl_fixture_interposer_tests PRIVATE version)
    add_test(NAME reshade_sl_fixture_interposers COMMAND reshade_sl_fixture_interposer_tests ${sunshine_sl_fixture_interposer_checks})
    set_tests_properties(reshade_sl_fixture_interposers PROPERTIES TIMEOUT 30)
    target_compile_features(reshade_ngx_depth_runtime_test PRIVATE cxx_std_17)
    target_include_directories(reshade_ngx_depth_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_ngx_depth_runtime_test PRIVATE nlohmann_json::nlohmann_json d3d12 dxgi dxguid d3dcompiler user32)
    if(MINGW)
      target_link_options(reshade_ngx_depth_runtime_test PRIVATE -static)
      target_link_options(reshade_sl_fixture_interposer_tests PRIVATE -static)
    endif()
    add_executable(reshade_adaptive_raw_runtime_test test_adaptive_raw_runtime.cpp)
    target_compile_features(reshade_adaptive_raw_runtime_test PRIVATE cxx_std_17)
    target_include_directories(reshade_adaptive_raw_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_adaptive_raw_runtime_test PRIVATE d3d12 dxgi dxguid d3dcompiler user32)
    if(MINGW)
      target_link_options(reshade_adaptive_raw_runtime_test PRIVATE -static)
    endif()
    add_executable(reshade_depth_probe_round_runtime_test test_depth_probe_round_runtime.cpp)
    target_compile_features(reshade_depth_probe_round_runtime_test PRIVATE cxx_std_17)
    target_include_directories(reshade_depth_probe_round_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_depth_probe_round_runtime_test PRIVATE d3d12 dxgi dxguid d3dcompiler user32)
    if(MINGW)
      target_link_options(reshade_depth_probe_round_runtime_test PRIVATE -static)
    endif()
    add_executable(reshade_depth_alternating_runtime_test test_depth_alternating_runtime.cpp)
    target_compile_features(reshade_depth_alternating_runtime_test PRIVATE cxx_std_17)
    target_include_directories(reshade_depth_alternating_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_depth_alternating_runtime_test PRIVATE d3d12 dxgi dxguid d3dcompiler user32)
    if(MINGW)
      target_link_options(reshade_depth_alternating_runtime_test PRIVATE -static)
    endif()
    add_executable(reshade_game3d_native_runtime_test test_game3d_native_runtime.cpp)
    target_link_libraries(reshade_game3d_native_runtime_test PRIVATE sunshine_game3d_core_runtime_test_archive user32)
    sunshine_view_clock(reshade_game3d_native_runtime_test)
    if(MINGW)
      target_link_options(reshade_game3d_native_runtime_test PRIVATE -static)
    endif()
    add_executable(reshade_game3d_native_depth_runtime_test test_game3d_native_depth_runtime.cpp)
    target_compile_features(reshade_game3d_native_depth_runtime_test PRIVATE cxx_std_17)
    target_include_directories(reshade_game3d_native_depth_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_game3d_native_depth_runtime_test PRIVATE d3d12 dxgi dxguid d3dcompiler user32)
    if(MINGW)
      target_link_options(reshade_game3d_native_depth_runtime_test PRIVATE -static)
    endif()
    add_executable(reshade_game3d_native_provider_runtime_test test_game3d_native_provider_runtime.cpp)
    target_compile_features(reshade_game3d_native_provider_runtime_test PRIVATE cxx_std_17)
    target_include_directories(reshade_game3d_native_provider_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_game3d_native_provider_runtime_test PRIVATE nlohmann_json::nlohmann_json d3d12 dxgi dxguid d3dcompiler user32)
    add_dependencies(reshade_game3d_native_provider_runtime_test SunshineSBSTest ${sunshine_sl_fixture_interposer_targets})
    if(MINGW)
      target_link_options(reshade_game3d_native_provider_runtime_test PRIVATE -static)
    endif()
    # The API contract matrix's runtime layer (README, API contract matrix):
    # the native provider fixture judged by the oracle, one GPU test per family.
    add_executable(reshade_contract_matrix_runtime_tests test_game3d_api_contract_runtime.cpp)
    target_compile_features(reshade_contract_matrix_runtime_tests PRIVATE cxx_std_17)
    target_include_directories(reshade_contract_matrix_runtime_tests SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_contract_matrix_runtime_tests PRIVATE nlohmann_json::nlohmann_json d3d12 dxgi dxguid d3dcompiler user32)
    add_dependencies(reshade_contract_matrix_runtime_tests SunshineSBSTest ${sunshine_sl_fixture_interposer_targets})
    if(MINGW)
      target_link_options(reshade_contract_matrix_runtime_tests PRIVATE -static)
    endif()
    # Seeded randomized frame timelines through the same fixture and
    # interposer, judged by the continuity invariant and the oracle at each
    # copy decision (README, Session-level tests).
    add_executable(reshade_game3d_session_timeline_runtime_test test_game3d_session_timeline_runtime.cpp)
    target_compile_features(reshade_game3d_session_timeline_runtime_test PRIVATE cxx_std_17)
    target_include_directories(reshade_game3d_session_timeline_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_game3d_session_timeline_runtime_test PRIVATE nlohmann_json::nlohmann_json d3d12 dxgi dxguid d3dcompiler user32)
    add_dependencies(reshade_game3d_session_timeline_runtime_test SunshineSBSTest reshade_frame_generation_interposer)
    if(MINGW)
      target_link_options(reshade_game3d_session_timeline_runtime_test PRIVATE -static)
    endif()
    add_executable(reshade_game3d_native_runtime_d3d11_test test_game3d_native_runtime_d3d11.cpp)
    add_executable(reshade_game3d_source_alpha_runtime_test test_game3d_source_alpha_runtime.cpp)
    target_compile_definitions(reshade_game3d_source_alpha_runtime_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(reshade_game3d_source_alpha_runtime_test PRIVATE sunshine_game3d_core_archive user32)
    if(MINGW)
      target_link_options(reshade_game3d_source_alpha_runtime_test PRIVATE -static)
    endif()
    target_link_libraries(reshade_game3d_native_runtime_d3d11_test PRIVATE sunshine_game3d_core_runtime_test_archive user32)
    if(MINGW)
      target_link_options(reshade_game3d_native_runtime_d3d11_test PRIVATE -static)
    endif()

    foreach(transport_target IN ITEMS reshade_game_present_d3d12_test)
      add_executable(${transport_target} test_runtime_present_d3d12.cpp)
      target_compile_features(${transport_target} PRIVATE cxx_std_17)
      set_target_properties(${transport_target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES)
      target_include_directories(${transport_target} SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
      target_include_directories(${transport_target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../..")
      target_link_libraries(${transport_target} PRIVATE d3d11 d3d12 dxgi dxguid user32)
      if(MINGW)
        target_link_options(${transport_target} PRIVATE -static)
      endif()
    endforeach()
    target_compile_definitions(reshade_game_present_d3d12_test PRIVATE SUNSHINE_GAME_EXPORT_FIXTURE)

    # The add-on's lifecycle under ReShade (README, Session-level tests): in
    # one process a startup device, devices destroyed while shaders compile or
    # the renderer builds on the pool, and game devices verified by a session
    # timeline, then destroyed with what they captured in flight.
    add_executable(reshade_addon_unload_runtime_test test_addon_unload_runtime.cpp)
    target_compile_features(reshade_addon_unload_runtime_test PRIVATE cxx_std_17)
    target_include_directories(reshade_addon_unload_runtime_test SYSTEM PRIVATE "${SUNSHINE_RESHADE_INCLUDE_DIR}")
    target_link_libraries(reshade_addon_unload_runtime_test PRIVATE nlohmann_json::nlohmann_json d3d12 dxgi dxguid d3dcompiler psapi user32)
    add_dependencies(reshade_addon_unload_runtime_test SunshineSBSTest reshade_frame_generation_interposer)
    if(MINGW)
      target_link_options(reshade_addon_unload_runtime_test PRIVATE -static)
    endif()

    # The GPU tests (README, GPU tests): `ctest -L gpu` runs, one at a time, the programs that drive
    # an official ReShade and those whose real GPU work no other test does. Each scenario is a test
    # of its own, so CTest's list is the inventory. A test whose input is missing is registered as
    # DISABLED, so CTest lists what did not run.
    set(SUNSHINE_GAME3D_RESHADE_RUNTIME "" CACHE FILEPATH
      "Official ReShade64.dll the GPU tests run with, of the version install-runtime.ps1 installs")
    set(SUNSHINE_GAME3D_RECEIVER "" CACHE FILEPATH
      "The host build's reshade_receiver_test.dll, with which the publication tests read the export")
    set(SUNSHINE_GAME3D_FROZEN_SHADERS "" CACHE PATH
      "Shader directory of the external SunshineGame3D.fx that the parity tests compare the renderer with")
    set(gpu_missing_inputs)
    # Another ReShade than the games get would prove nothing for them. The configure re-runs when the
    # installer or the DLL changes.
    file(STRINGS install-runtime.ps1 gpu_reshade_version REGEX "^\\$reshadeVersion = '")
    string(REGEX REPLACE ".*'(.+)'.*" "\\1" gpu_reshade_version "${gpu_reshade_version}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS install-runtime.ps1)
    set(gpu_reshade_found "no DLL")
    if(EXISTS "${SUNSHINE_GAME3D_RESHADE_RUNTIME}")
      file(STRINGS "${SUNSHINE_GAME3D_RESHADE_RUNTIME}" gpu_reshade_found LIMIT_COUNT 1 ENCODING UTF-16LE
        REGEX "^[0-9]+\\.[0-9]+\\.[0-9]+$")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SUNSHINE_GAME3D_RESHADE_RUNTIME}")
    endif()
    if(NOT gpu_reshade_found STREQUAL gpu_reshade_version)
      list(APPEND gpu_missing_inputs SUNSHINE_GAME3D_RESHADE_RUNTIME)
      message(WARNING "The GPU tests that run ReShade are disabled: SUNSHINE_GAME3D_RESHADE_RUNTIME must name the "
        "official ReShade64.dll ${gpu_reshade_version} (README, GPU tests), but is "
        "\"${SUNSHINE_GAME3D_RESHADE_RUNTIME}\" (${gpu_reshade_found})")
    endif()
    if(NOT EXISTS "${SUNSHINE_GAME3D_RECEIVER}")
      list(APPEND gpu_missing_inputs SUNSHINE_GAME3D_RECEIVER)
      message(WARNING "The publication tests (reshade_runtime_d3d11_* and reshade_game_present_d3d12_*) are disabled: "
        "SUNSHINE_GAME3D_RECEIVER must name the host build's reshade_receiver_test.dll (README, GPU tests), but "
        "is \"${SUNSHINE_GAME3D_RECEIVER}\"")
    endif()
    if(NOT EXISTS "${SUNSHINE_GAME3D_FROZEN_SHADERS}/SunshineGame3D.fx")
      list(APPEND gpu_missing_inputs SUNSHINE_GAME3D_FROZEN_SHADERS)
      message(WARNING "The parity tests (reshade_game3d_native_runtime_*) are disabled: "
        "SUNSHINE_GAME3D_FROZEN_SHADERS must name the external SunshineGame3D.fx's directory (README, GPU tests), "
        "but is \"${SUNSHINE_GAME3D_FROZEN_SHADERS}\"")
    endif()

    # The programs refuse an output directory that exists.
    set(gpu_output "${CMAKE_CURRENT_BINARY_DIR}/gpu_tests")
    add_test(NAME reshade_gpu_output COMMAND "${CMAKE_COMMAND}" -E rm -rf "${gpu_output}")
    set_tests_properties(reshade_gpu_output PROPERTIES FIXTURES_SETUP gpu_output LABELS "contract;gpu")
    # In ARGS, @RESHADE@ is the runtime and @OUTPUT@ the test's own output directory. NEEDS names the
    # setting of a further input, CONTRACT adds the test to the contract tests, and the timeout (s) is
    # a little longer than the program's own watchdog, if it has one.
    function(add_gpu_test name target timeout)
      cmake_parse_arguments(PARSE_ARGV 3 arg "CONTRACT" "NEEDS;ENVIRONMENT" "ARGS")
      if("@RESHADE@" IN_LIST arg_ARGS)
        list(APPEND arg_NEEDS SUNSHINE_GAME3D_RESHADE_RUNTIME)
      endif()
      string(REPLACE "@RESHADE@" "${SUNSHINE_GAME3D_RESHADE_RUNTIME}" arguments "${arg_ARGS}")
      string(REPLACE "@OUTPUT@" "${gpu_output}/${name}" arguments "${arguments}")
      add_test(NAME ${name} COMMAND ${target} ${arguments})
      set_tests_properties(${name} PROPERTIES LABELS gpu RUN_SERIAL TRUE RESOURCE_LOCK gpu
        SKIP_RETURN_CODE 77 TIMEOUT ${timeout} ENVIRONMENT "${arg_ENVIRONMENT}")
      if(arg_CONTRACT)
        set_tests_properties(${name} PROPERTIES LABELS "contract;gpu")
      endif()
      if("@OUTPUT@" IN_LIST arg_ARGS)
        set_tests_properties(${name} PROPERTIES FIXTURES_REQUIRED gpu_output)
      endif()
      foreach(input IN LISTS arg_NEEDS)
        if(input IN_LIST gpu_missing_inputs)
          set_tests_properties(${name} PROPERTIES DISABLED TRUE)
        endif()
      endforeach()
    endfunction()

    # Without ReShade: the native shader's compile and reflection (CPU only), the export ring, the
    # content sampler and the capture owner.
    add_gpu_test(reshade_game3d_native_shader reshade_game3d_native_shader_test 300
      ARGS "${CMAKE_CURRENT_SOURCE_DIR}/game3d_native.hlsl" @OUTPUT@)
    add_gpu_test(reshade_exporter_async-ring reshade_exporter_tests 30 ARGS --async-ring)
    add_gpu_test(reshade_depth_sampler_d3d11 reshade_depth_sampler_d3d11_test 120)
    add_gpu_test(reshade_depth_queue_cycle reshade_depth_queue_cycle_test 60)
    foreach(mode IN ITEMS expect-cycle pipeline foreign-reclaim)
      add_gpu_test(reshade_depth_queue_cycle_${mode} reshade_depth_queue_cycle_test 60 ARGS --${mode})
    endforeach()
    add_gpu_test(reshade_depth_queue_cycle_content reshade_depth_queue_cycle_test 60 ARGS --content 3840 2160)
    add_gpu_test(reshade_diagnostic_texture_capture reshade_diagnostic_texture_capture_test 180)
    add_gpu_test(reshade_diagnostic_texture_capture_gpu-validation reshade_diagnostic_texture_capture_test 180
      ARGS --gpu-validation)

    # Its folder of temporary files stays in the build directory.
    add_gpu_test(reshade_runtime_d3d12 reshade_runtime_d3d12_test 60
      ENVIRONMENT "TMP=${CMAKE_CURRENT_BINARY_DIR}/Testing/Temporary" ARGS @RESHADE@)

    # Most programs take the runtime, the directory of the effect they boot it with, the test add-on
    # and their output.
    set(gpu_addon "$<TARGET_FILE:SunshineSBSTest>")
    set(gpu_boot @RESHADE@ "${CMAKE_CURRENT_SOURCE_DIR}/test_boot_effect" "${gpu_addon}" @OUTPUT@)
    set(gpu_interposer "$<TARGET_FILE:reshade_frame_generation_interposer>")

    # The API contract matrix's runtime layer: each family with its interposers, one per release (ngx
    # needs the 2.7.30 interposer for DLSS-G's frame-generation scope, generic none).
    foreach(family IN ITEMS "sl26|legacy_v2_interposer" "sl27|frame_generation_interposer"
        "sl212_214|sl_v2_14_1_interposer" "sl215_30|sl_v2_15_0_interposer|sl_v3_0_0_interposer"
        "ngx|frame_generation_interposer" "generic" "ui|sl_v2_14_1_interposer")
      string(REPLACE "|" ";" family_interposers "${family}")
      list(POP_FRONT family_interposers family)
      list(TRANSFORM family_interposers REPLACE "(.+)" "$<TARGET_FILE:reshade_\\1>")
      add_gpu_test(reshade_contract_matrix_runtime_${family} reshade_contract_matrix_runtime_tests 240 CONTRACT
        ARGS --family ${family} ${gpu_boot} ${family_interposers})
    endforeach()
    # The session-level tests: the provider fixture's frame scripts judged by the continuity
    # invariant (without FG, the display cases that the FG run leaves out), its UI modes with public
    # tags only, the fixed set of seeded timelines and the add-on's lifecycle.
    add_gpu_test(reshade_native_provider_continuity reshade_game3d_native_provider_runtime_test 240 CONTRACT
      ARGS ${gpu_boot} 1280 720 ${gpu_interposer})
    add_gpu_test(reshade_native_provider_without-fg reshade_game3d_native_provider_runtime_test 240
      ARGS ${gpu_boot} 1280 720)
    add_gpu_test(reshade_native_provider_public-ui reshade_game3d_native_provider_runtime_test 240
      ENVIRONMENT "SUNSHINE_GAME3D_UI_PUBLIC_TAG_TEST=1" ARGS ${gpu_boot} 1280 720 ${gpu_interposer})
    add_gpu_test(reshade_native_provider_public-ui-failed-off reshade_game3d_native_provider_runtime_test 240
      ENVIRONMENT "SUNSHINE_GAME3D_UI_PUBLIC_TAG_TEST=1;SUNSHINE_GAME3D_UI_FAILED_OFF_TEST=1"
      ARGS ${gpu_boot} 1280 720 ${gpu_interposer})
    add_gpu_test(reshade_session_timelines reshade_game3d_session_timeline_runtime_test 480 CONTRACT
      ARGS ${gpu_boot} ${gpu_interposer})
    add_gpu_test(reshade_addon_unload_runtime reshade_addon_unload_runtime_test 200 CONTRACT
      ARGS ${gpu_boot} ${gpu_interposer})

    # Depth from the game's API calls. The environment selects these programs' modes.
    add_gpu_test(reshade_streamline_direct_runtime reshade_streamline_direct_runtime_test 320
      ARGS ${gpu_boot} 1280 720)
    foreach(mode IN ITEMS COLD_V1 PRIVATE_STATE PACKED_V1 COMMAND_CAPACITY PENDING_EVALUATION LARGE_BATCH
        MATRIX_CHANGE)
      add_gpu_test(reshade_streamline_direct_runtime_${mode} reshade_streamline_direct_runtime_test 320
        ENVIRONMENT "SUNSHINE_STREAMLINE_${mode}_TEST=1" ARGS ${gpu_boot} 1280 720)
    endforeach()
    add_gpu_test(reshade_ngx_depth_runtime reshade_ngx_depth_runtime_test 320 ARGS ${gpu_boot} 1280 720)
    foreach(modes IN ITEMS STATE_PRESSURE CROSS_QUEUE "CROSS_QUEUE|CROSS_QUEUE_COMPLETED"
        "CROSS_QUEUE|CROSS_QUEUE_COMPLETED|CROSS_QUEUE_NO_COPY_OUT")
      string(REPLACE "|" ";" modes "${modes}")
      list(GET modes -1 mode)
      list(TRANSFORM modes REPLACE "(.+)" "SUNSHINE_NGX_\\1_TEST=1")
      add_gpu_test(reshade_ngx_depth_runtime_${mode} reshade_ngx_depth_runtime_test 320
        ENVIRONMENT "${modes}" ARGS ${gpu_boot} 1280 720)
    endforeach()

    # Generic depth: its selection, its use by native Game 3D, and alternating allocations.
    add_gpu_test(reshade_game3d_native_depth_runtime reshade_game3d_native_depth_runtime_test 140 ARGS ${gpu_boot})
    add_gpu_test(reshade_depth_selection_runtime reshade_depth_selection_runtime_test 170 ARGS ${gpu_boot})
    foreach(mode IN ITEMS coverage-only reload-only depth-binding-only)
      add_gpu_test(reshade_depth_selection_runtime_${mode} reshade_depth_selection_runtime_test 170
        ARGS ${gpu_boot} 1280 720 --${mode})
    endforeach()
    add_gpu_test(reshade_depth_selection_runtime_d3d11 reshade_depth_selection_runtime_d3d11_test 140 ARGS ${gpu_boot})
    add_gpu_test(reshade_depth_probe_round_runtime reshade_depth_probe_round_runtime_test 170 ARGS ${gpu_boot})
    foreach(mode IN ITEMS native-priority set-challenger set-repromotion set-repromotion-kept)
      add_gpu_test(reshade_depth_probe_round_runtime_${mode} reshade_depth_probe_round_runtime_test 170
        ARGS ${gpu_boot} --${mode})
    endforeach()
    add_gpu_test(reshade_depth_alternating_runtime reshade_depth_alternating_runtime_test 380 ARGS ${gpu_boot})
    foreach(mode IN ITEMS overlap interrupted-startup moving-startup rotating-startup crowded-rotating-startup
        flat-startup layout copy-history copy-end copy-rescue copy-rescue-rect copy-rescue-pass-clear
        copy-rescue-discard copy-rescue-boxed gap-none gap-double gap-ui gap-overlay gap-long gap-cleared gap-cut
        second-swapchain second-swapchain-between end-discard resume-pass)
      add_gpu_test(reshade_depth_alternating_runtime_${mode} reshade_depth_alternating_runtime_test 380
        ARGS ${gpu_boot} --${mode})
    endforeach()
    foreach(transfer IN ITEMS scrgb pq)
      foreach(convention IN ITEMS normal reversed)
        add_gpu_test(reshade_adaptive_raw_runtime_${transfer}_${convention} reshade_adaptive_raw_runtime_test 200
          ARGS ${gpu_boot} ${transfer} ${convention} 1280 720)
      endforeach()
    endforeach()

    # The renderer against the external effect, the UI mask from the source's alpha, and the export
    # read by the host's receiver.
    foreach(transfer IN ITEMS srgb scrgb pq)
      add_gpu_test(reshade_game3d_native_runtime_${transfer} reshade_game3d_native_runtime_test 200
        NEEDS SUNSHINE_GAME3D_FROZEN_SHADERS
        ARGS @RESHADE@ "${SUNSHINE_GAME3D_FROZEN_SHADERS}" @OUTPUT@ ${transfer})
      add_gpu_test(reshade_game3d_native_runtime_d3d11_${transfer} reshade_game3d_native_runtime_d3d11_test 140
        NEEDS SUNSHINE_GAME3D_FROZEN_SHADERS
        ARGS @RESHADE@ "${SUNSHINE_GAME3D_FROZEN_SHADERS}" @OUTPUT@ ${transfer})
      add_gpu_test(reshade_runtime_d3d11_${transfer} reshade_runtime_test 60 NEEDS SUNSHINE_GAME3D_RECEIVER
        ARGS @RESHADE@ "${gpu_addon}" @OUTPUT@ ${transfer} "${SUNSHINE_GAME3D_RECEIVER}")
      add_gpu_test(reshade_game_present_d3d12_${transfer} reshade_game_present_d3d12_test 60
        NEEDS SUNSHINE_GAME3D_RECEIVER
        ARGS @RESHADE@ "${gpu_addon}" @OUTPUT@ ${transfer} "${SUNSHINE_GAME3D_RECEIVER}")
    endforeach()
    add_gpu_test(reshade_runtime_d3d11_child-window reshade_runtime_test 60 NEEDS SUNSHINE_GAME3D_RECEIVER
      ENVIRONMENT "SUNSHINE_RUNTIME_CHILD_WINDOW=1"
      ARGS @RESHADE@ "${gpu_addon}" @OUTPUT@ srgb "${SUNSHINE_GAME3D_RECEIVER}")
    add_gpu_test(reshade_game_present_d3d12_migrated-settings reshade_game_present_d3d12_test 60
      NEEDS SUNSHINE_GAME3D_RECEIVER ENVIRONMENT "SUNSHINE_GAME3D_NATIVE_MIGRATED=1"
      ARGS @RESHADE@ "${gpu_addon}" @OUTPUT@ srgb "${SUNSHINE_GAME3D_RECEIVER}")
    add_gpu_test(reshade_game3d_source_alpha_runtime reshade_game3d_source_alpha_runtime_test 900
      ARGS @RESHADE@ @OUTPUT@ srgb 1920 1080)
  else()
    message(STATUS "GPU tests not built: configure with -DSUNSHINE_SBS_RUNTIME_TESTS=ON (README, GPU tests)")
  endif()
endif()
