cmake_minimum_required(VERSION 3.20)

project(sunshine_tools)

include_directories(${CMAKE_SOURCE_DIR})

add_executable(dxgi-info dxgi.cpp)
set_target_properties(dxgi-info PROPERTIES CXX_STANDARD 23)
target_link_libraries(dxgi-info
        ${CMAKE_THREAD_LIBS_INIT}
        dxgi
        ${PLATFORM_LIBRARIES})
target_compile_options(dxgi-info PRIVATE ${SUNSHINE_COMPILE_OPTIONS})

add_executable(audio-info audio.cpp utils.cpp)
set_target_properties(audio-info PROPERTIES CXX_STANDARD 23)
target_link_libraries(audio-info
        ${Boost_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
        ksuser
        ${PLATFORM_LIBRARIES})
target_compile_options(audio-info PRIVATE ${SUNSHINE_COMPILE_OPTIONS})

add_executable(sunshinesvc sunshinesvc.cpp)
set_target_properties(sunshinesvc PROPERTIES CXX_STANDARD 23)
target_link_libraries(sunshinesvc
        ${CMAKE_THREAD_LIBS_INIT}
        wtsapi32
        ${PLATFORM_LIBRARIES})
target_compile_options(sunshinesvc PRIVATE ${SUNSHINE_COMPILE_OPTIONS})

if(WIN32)
    # Out-of-process Chromium IAccessible2 tag:video geometry helper. Keeping
    # COM traversal outside Sunshine contains slow or hung providers.
    add_executable(video-dom-info video_dom_probe/main.cpp)
    set_target_properties(video-dom-info PROPERTIES CXX_STANDARD 23)
    target_link_libraries(video-dom-info
            dwmapi
            ole32
            oleacc
            oleaut32
            user32
            uuid)
    target_compile_options(video-dom-info PRIVATE ${SUNSHINE_COMPILE_OPTIONS})
    add_executable(sunshine-video-bridge video_dom_probe/native_bridge.cpp)
    set_target_properties(sunshine-video-bridge PROPERTIES CXX_STANDARD 23)
    target_link_libraries(sunshine-video-bridge PRIVATE user32)
    target_compile_options(sunshine-video-bridge PRIVATE ${SUNSHINE_COMPILE_OPTIONS})
    add_custom_target(browser-extension
            COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/video_dom_probe/extension"
                "${CMAKE_CURRENT_BINARY_DIR}/browser-extension"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/video_dom_probe/register-browser.ps1"
                "${CMAKE_CURRENT_BINARY_DIR}/register-browser.ps1"
            VERBATIM)
    add_dependencies(video-dom-info sunshine-video-bridge browser-extension)
    install(TARGETS video-dom-info sunshine-video-bridge RUNTIME DESTINATION "tools" COMPONENT application)
    install(DIRECTORY video_dom_probe/extension/ DESTINATION "tools/browser-extension" COMPONENT application)
    install(FILES video_dom_probe/register-browser.ps1 DESTINATION "tools" COMPONENT application)
endif()
