cmake_minimum_required(VERSION 3.24)
project(IMaoCoordinateOffline LANGUAGES CXX)
if(NOT MSVC)
    message(FATAL_ERROR "The Windows coordinate tools require MSVC")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
get_filename_component(IMAO_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(IMAO_DEPENDENCY_ROOT "${IMAO_SOURCE_ROOT}" CACHE PATH "Checkout with existing local dependencies")
set(OPENCV_DIR "${IMAO_DEPENDENCY_ROOT}/third_party/build/opencv-4.11.0" CACHE PATH "OpenCV build")
find_package(OpenCV REQUIRED PATHS "${OPENCV_DIR}" NO_DEFAULT_PATH)

# The sampler and its fixtures use only the capture engine and OpenCV. A
# standalone kit must configure even when the old recognizer SDK is absent.
option(IMAO_COORDINATE_CAPTURE_ONLY "Configure only the coordinate sampler and its tests" OFF)
add_executable(IMaoCoordinateSampleTests SampleStoreTests.cpp)
set_property(SOURCE SampleStoreTests.cpp APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/SampleStore.h")
target_compile_options(IMaoCoordinateSampleTests PRIVATE /utf-8 /bigobj)
target_compile_definitions(IMaoCoordinateSampleTests PRIVATE NOMINMAX)
target_include_directories(IMaoCoordinateSampleTests PRIVATE ${OpenCV_INCLUDE_DIRS}
    "${IMAO_DEPENDENCY_ROOT}/IMao-Core/packages/nlohmann" "${IMAO_SOURCE_ROOT}/IMao-Core/src")
target_link_libraries(IMaoCoordinateSampleTests PRIVATE ${OpenCV_LIBS} bcrypt)

add_library(IMaoCoordinateCaptureEngine STATIC CaptureEngine.cpp)
target_compile_options(IMaoCoordinateCaptureEngine PRIVATE /utf-8 /bigobj)
target_compile_definitions(IMaoCoordinateCaptureEngine PUBLIC NOMINMAX)
target_include_directories(IMaoCoordinateCaptureEngine PUBLIC ${OpenCV_INCLUDE_DIRS}
    "${IMAO_DEPENDENCY_ROOT}/IMao-Core/packages/nlohmann" "${IMAO_SOURCE_ROOT}/IMao-Core/src")
target_link_libraries(IMaoCoordinateCaptureEngine PUBLIC ${OpenCV_LIBS} bcrypt d3d11 dxgi windowsapp runtimeobject dwmapi user32 gdi32 ole32)
add_executable(IMaoCoordinateCaptureTests SampleCaptureTests.cpp)
target_compile_options(IMaoCoordinateCaptureTests PRIVATE /utf-8 /bigobj)
target_link_libraries(IMaoCoordinateCaptureTests PRIVATE IMaoCoordinateCaptureEngine)
add_executable(IMaoCoordinateSampleCapture SampleCaptureMain.cpp)
target_compile_options(IMaoCoordinateSampleCapture PRIVATE /utf-8 /bigobj)
target_link_libraries(IMaoCoordinateSampleCapture PRIVATE IMaoCoordinateCaptureEngine)
add_executable(IMaoCoordinateLauncherFixture LauncherFixture.cpp)
target_compile_options(IMaoCoordinateLauncherFixture PRIVATE /utf-8)

if(IMAO_COORDINATE_CAPTURE_ONLY)
    return()
endif()

set(PADDLE_LIB "${IMAO_DEPENDENCY_ROOT}/third_party/paddle-inference-3.0.0" CACHE PATH "Paddle root")
# Compile the actual preprocessing body without adding a configurable ROI to the runtime.
# A changed extraction boundary fails configuration explicitly instead of using an old copy.
set(_preprocess_source "${IMAO_SOURCE_ROOT}/IMao-Core/src/Coordinate/IdentifyWorldCoordinates/IdentifyWorldCoordinates.cpp")
set(_parser_source "${IMAO_SOURCE_ROOT}/IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CoordinateCandidate.cpp")
set(_adapter_source "${CMAKE_CURRENT_SOURCE_DIR}/main.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_preprocess_source}" "${_parser_source}" "${_adapter_source}")
file(SHA256 "${_preprocess_source}" _preprocess_sha256)
file(SHA256 "${_parser_source}" _parser_sha256)
file(SHA256 "${_adapter_source}" _adapter_sha256)
set(_path_preprocessingSource "${_preprocess_source}")
set(_path_parserSource "${_parser_source}")
set(_path_nativeAdapterSource "${_adapter_source}")
set(_path_nativeBuildConfiguration "${CMAKE_CURRENT_LIST_FILE}")
set(_path_parserHeader "${IMAO_SOURCE_ROOT}/IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CoordinateCandidate.h")
set(_path_coordinateStructHeader "${IMAO_SOURCE_ROOT}/IMao-Core/src/Coordinate/CoordinateStruct.h")
set(_path_hudLayoutHeader "${IMAO_SOURCE_ROOT}/IMao-Core/src/Coordinate/HudLayout.h")
set(_path_ppocrLibrary "${IMAO_SOURCE_ROOT}/IMao-Core/paddleocr_cpp_infer/lib/ppocr.lib")
set(_path_ppocrHeader "${IMAO_SOURCE_ROOT}/IMao-Core/paddleocr_cpp_infer/include/ocr_rec.h")
set(_path_ppocrPreprocessHeader "${IMAO_SOURCE_ROOT}/IMao-Core/paddleocr_cpp_infer/include/preprocess_op.h")
set(_path_ppocrUtilityHeader "${IMAO_SOURCE_ROOT}/IMao-Core/paddleocr_cpp_infer/include/utility.h")
set(_path_offlinePreprocessingHeader "${CMAKE_CURRENT_SOURCE_DIR}/OfflinePreprocessing.h")
set(_path_offlineClockBoundaryHeader "${CMAKE_CURRENT_SOURCE_DIR}/OfflineClockBoundary.h")
set(_fingerprint "{}")
foreach(_key preprocessingSource parserSource nativeAdapterSource nativeBuildConfiguration
    parserHeader coordinateStructHeader hudLayoutHeader ppocrLibrary ppocrHeader ppocrPreprocessHeader ppocrUtilityHeader offlinePreprocessingHeader offlineClockBoundaryHeader)
    file(SHA256 "${_path_${_key}}" _sha)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_path_${_key}}")
    string(JSON _fingerprint SET "${_fingerprint}" "${_key}" "\"${_sha}\"")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/CoordinateBuildFingerprint.generated.h"
    "// Build-time hashes of the directly used project sources/headers/library.\ninline constexpr const char* kCoordinateBuildFingerprint = R\"IMAO(${_fingerprint})IMAO\";\n")
# Only this executable sees the extended model allowance. Never edit the runtime header
# or pretend the English model is a different model by rewriting its inference.yml.
file(READ "${_path_ppocrHeader}" _offline_rec_header)
set(_original_guard "model_name != \"PP-OCRv5_server_rec\")")
string(FIND "${_offline_rec_header}" "${_original_guard}" _guard_at)
if(_guard_at LESS 0)
    message(FATAL_ERROR "Cannot locate recognizer model guard; review offline compatibility")
endif()
string(REPLACE "${_original_guard}"
    "model_name != \"PP-OCRv5_server_rec\" && model_name != \"en_PP-OCRv5_mobile_rec\")"
    _offline_rec_header "${_offline_rec_header}")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/include")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/include/ocr_rec.h" "${_offline_rec_header}")
file(READ "${_preprocess_source}" _source)
string(FIND "${_source}" "std::vector<cv::Mat> PreprocessCoordinateRegion(" _start)
string(FIND "${_source}" "\nclass CoordinateRecognizerRuntime {" _end)
if(_start LESS 0 OR _end LESS _start)
    message(FATAL_ERROR "Cannot locate the production preprocessing body; update the offline extraction boundary")
endif()
math(EXPR _length "${_end}-${_start}")
string(SUBSTRING "${_source}" ${_start} ${_length} _body)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/CoordinatePreprocessing.generated.h" "// Generated from the current runtime source. Do not edit.\n${_body}\n")
set(_width_cap "std::min(scaledWidth, 312)")
string(FIND "${_body}" "${_width_cap}" _cap_at)
if(_cap_at LESS 0)
    message(FATAL_ERROR "Production width cap changed; review aspect experiment")
endif()
string(REPLACE "${_width_cap}" "scaledWidth" _aspect_body "${_body}")
string(REPLACE "PreprocessCoordinateRegion(" "PreprocessCoordinateRegionAspect(" _aspect_body "${_aspect_body}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/CoordinateAspectPreprocessing.generated.h" "// Offline aspect experiment; generated from production body.\n${_aspect_body}\n")

add_executable(IMaoCoordinateOffline main.cpp
    "${IMAO_SOURCE_ROOT}/IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CoordinateCandidate.cpp")
target_compile_options(IMaoCoordinateOffline PRIVATE /utf-8 /bigobj)
target_compile_definitions(IMaoCoordinateOffline PRIVATE NOMINMAX USE_MKL STATIC_LIB YAML_CPP_STATIC_DEFINE GOOGLE_GLOG_DLL_DECL=)
target_compile_definitions(IMaoCoordinateOffline PRIVATE
    IMAO_PREPROCESS_SHA256="${_preprocess_sha256}" IMAO_PARSER_SHA256="${_parser_sha256}"
    IMAO_ADAPTER_SHA256="${_adapter_sha256}" IMAO_COMPILER_VERSION="${CMAKE_CXX_COMPILER_VERSION}")
target_include_directories(IMaoCoordinateOffline PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}" "${IMAO_SOURCE_ROOT}/IMao-Core/src"
    "${IMAO_DEPENDENCY_ROOT}/IMao-Core/packages/nlohmann"
    "${IMAO_SOURCE_ROOT}/IMao-Core/paddleocr_cpp_infer"
    "${PADDLE_LIB}/paddle/include" ${OpenCV_INCLUDE_DIRS})
foreach(_dependency protobuf glog gflags xxhash yaml-cpp zlib mklml onednn)
    target_include_directories(IMaoCoordinateOffline PRIVATE "${PADDLE_LIB}/third_party/install/${_dependency}/include")
    target_link_directories(IMaoCoordinateOffline PRIVATE "${PADDLE_LIB}/third_party/install/${_dependency}/lib")
endforeach()
target_link_libraries(IMaoCoordinateOffline PRIVATE
    "${IMAO_SOURCE_ROOT}/IMao-Core/paddleocr_cpp_infer/lib/ppocr.lib"
    "${PADDLE_LIB}/paddle/lib/paddle_inference.lib"
    mklml libiomp5md mkldnn glog gflags_static libprotobuf xxhash yaml-cpp
    ${OpenCV_LIBS} shlwapi)

add_executable(IMaoCoordinatePreprocessingTests PreprocessingTests.cpp)
add_executable(IMaoCoordinateClockTests ClockBoundaryTests.cpp
    "${IMAO_SOURCE_ROOT}/IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CoordinateCandidate.cpp")
target_compile_options(IMaoCoordinateClockTests PRIVATE /utf-8)
target_compile_definitions(IMaoCoordinateClockTests PRIVATE NOMINMAX)
target_include_directories(IMaoCoordinateClockTests PRIVATE "${IMAO_SOURCE_ROOT}/IMao-Core/src" ${OpenCV_INCLUDE_DIRS}
    "${IMAO_DEPENDENCY_ROOT}/IMao-Core/packages/nlohmann")
target_link_libraries(IMaoCoordinateClockTests PRIVATE ${OpenCV_LIBS})
target_compile_options(IMaoCoordinatePreprocessingTests PRIVATE /utf-8)
target_include_directories(IMaoCoordinatePreprocessingTests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" ${OpenCV_INCLUDE_DIRS}
    "${IMAO_SOURCE_ROOT}/IMao-Core/paddleocr_cpp_infer")
target_link_libraries(IMaoCoordinatePreprocessingTests PRIVATE ${OpenCV_LIBS}
    "${IMAO_SOURCE_ROOT}/IMao-Core/paddleocr_cpp_infer/lib/ppocr.lib")
