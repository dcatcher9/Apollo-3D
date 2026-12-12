# The selected Windows SDK owns the headers, all three import libraries and
# every runtime DLL. Do not combine a previous configure's imports with a new
# runtime, even if the old files still exist or are on CMAKE_PREFIX_PATH.
set(TENSORRT_DIR "$ENV{TENSORRT_DIR}" CACHE PATH "Path to the extracted TensorRT Windows SDK")
foreach(_derived IN ITEMS TENSORRT_INCLUDE_DIR TENSORRT_LIBRARY TENSORRT_PLUGIN_LIBRARY
        TENSORRT_PARSERS_LIBRARY PROJECT_TENSORRT_DLLS)
    unset(${_derived} CACHE)
    unset(${_derived})
endforeach()

if(NOT TENSORRT_DIR OR NOT IS_DIRECTORY "${TENSORRT_DIR}")
    message(FATAL_ERROR "Set TENSORRT_DIR to the extracted TensorRT C++ Windows SDK: ${TENSORRT_DIR}")
endif()
file(REAL_PATH "${TENSORRT_DIR}" _trt_root)

function(_sunshine_check_trt_file path)
    file(REAL_PATH "${path}" _resolved)
    cmake_path(IS_PREFIX _trt_root "${_resolved}" NORMALIZE _inside)
    if(NOT _inside OR NOT EXISTS "${path}" OR IS_DIRECTORY "${path}")
        message(FATAL_ERROR "Missing TensorRT SDK file or path outside TENSORRT_DIR: ${path}")
    endif()
endfunction()

set(TENSORRT_INCLUDE_DIR "${_trt_root}/include")
foreach(_header IN ITEMS NvInfer.h NvInferPlugin.h NvOnnxParser.h NvInferVersion.h)
    _sunshine_check_trt_file("${TENSORRT_INCLUDE_DIR}/${_header}")
endforeach()
file(STRINGS "${TENSORRT_INCLUDE_DIR}/NvInferVersion.h" _trt_version
    REGEX "^#[ \t]*define[ \t]+(NV_TENSORRT_MAJOR|TRT_MAJOR_ENTERPRISE)[ \t]+[0-9]+")
if(NOT _trt_version MATCHES "[ \t]([0-9]+)")
    message(FATAL_ERROR "Cannot determine TensorRT major version in ${TENSORRT_INCLUDE_DIR}/NvInferVersion.h")
endif()
set(_trt_major "${CMAKE_MATCH_1}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TENSORRT_INCLUDE_DIR}/NvInferVersion.h")

# Some SDKs place runtime libraries in lib instead of bin. Ambiguous names
# would otherwise be overwritten by copy_if_different in filesystem order.
file(GLOB TENSORRT_DLLS CONFIGURE_DEPENDS LIST_DIRECTORIES false
    "${_trt_root}/bin/*.dll" "${_trt_root}/lib/*.dll")
set(_trt_names "")
foreach(_dll IN LISTS TENSORRT_DLLS)
    _sunshine_check_trt_file("${_dll}")
    get_filename_component(_name "${_dll}" NAME)
    string(TOLOWER "${_name}" _name)
    if(_name IN_LIST _trt_names)
        message(FATAL_ERROR "Duplicate TensorRT runtime DLL in bin and lib: ${_name}")
    endif()
    if(_name MATCHES "^(nvinfer|nvonnxparser).*_([0-9]+)\\.dll$" AND
            NOT CMAKE_MATCH_2 STREQUAL _trt_major)
        message(FATAL_ERROR "TensorRT runtime DLL disagrees with the SDK header version: ${_dll}")
    endif()
    list(APPEND _trt_names "${_name}")
endforeach()

function(_sunshine_import_trt target library stem)
    find_library(${library} NAMES "${stem}_${_trt_major}" "${stem}"
        PATHS "${_trt_root}/lib" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    _sunshine_check_trt_file("${${library}}")
    if(NOT "${stem}_${_trt_major}.dll" IN_LIST _trt_names AND NOT "${stem}.dll" IN_LIST _trt_names)
        message(FATAL_ERROR "Missing TensorRT runtime DLL for ${stem} in ${_trt_root}/bin or lib")
    endif()
    add_library(TensorRT::${target} SHARED IMPORTED)
    set_target_properties(TensorRT::${target} PROPERTIES
        IMPORTED_IMPLIB "${${library}}"
        INTERFACE_INCLUDE_DIRECTORIES "${TENSORRT_INCLUDE_DIR};${CMAKE_SOURCE_DIR}/third-party/stub_cuda")
endfunction()

_sunshine_import_trt(TensorRT TENSORRT_LIBRARY nvinfer)
_sunshine_import_trt(NvInferPlugin TENSORRT_PLUGIN_LIBRARY nvinfer_plugin)
_sunshine_import_trt(NvOnnxParser TENSORRT_PARSERS_LIBRARY nvonnxparser)
set(PROJECT_TENSORRT_DLLS "${TENSORRT_DLLS}" CACHE INTERNAL "TensorRT DLLs to package")
message(STATUS "Found TensorRT ${_trt_major} SDK in ${_trt_root}")
