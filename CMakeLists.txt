cmake_minimum_required(VERSION 3.14)
# Embedded resources have explicit dependencies below. cmcldeps would bypass
# the localized compiler-output adapter used by C++ compilation.
set(CMAKE_NINJA_CMCLDEPS_RC 0)
project(IMao-Core CXX C)
include(cmake/DetectMsvcIncludes.cmake)

SET(DEMO_NAME "IMao-CoreHost")

if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "IMao-Core requires the MSVC toolchain on Windows.")
endif()

if(CMAKE_GENERATOR MATCHES "Visual Studio")
    set(CMAKE_CONFIGURATION_TYPES "Release" CACHE STRING "" FORCE)
    
    include_external_msproject(
        IMao-WinUI
        ${CMAKE_SOURCE_DIR}/IMao-WinUI/IMao-WinUI.csproj
    )
    
    include_external_msproject(
        IMao-WinUI.Core
        ${CMAKE_SOURCE_DIR}/IMao-WinUI.Core/IMao-WinUI.Core.csproj
    )

    add_dependencies(IMao-WinUI ${DEMO_NAME})
endif()

if(MSVC)
    add_compile_options(/source-charset:utf-8 /execution-charset:utf-8)
else()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fexec-charset=UTF-8")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fexec-charset=UTF-8")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

SET(OPENCV_DIR "" CACHE PATH "Directory containing OpenCVConfig.cmake")
option(IMAO_ENABLE_DIAGNOSTICS "Write bounded runtime screenshots and event logs for map matching diagnostics" OFF)
option(IMAO_GENERATE_LINK_MAP "Write a link map for native crash offset diagnosis" OFF)
# Keep the existing spatial regression suites active in regular builds.
set_property(SOURCE IMao-Core/tests/CoordinateRuntimeTests.cpp IMao-Core/tests/DirectionTests.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS IMAO_SPATIAL_PREVIEW=1)

macro(safe_set_static_flag)
    foreach(flag_var
        CMAKE_CXX_FLAGS CMAKE_CXX_FLAGS_DEBUG CMAKE_CXX_FLAGS_RELEASE
        CMAKE_CXX_FLAGS_MINSIZEREL CMAKE_CXX_FLAGS_RELWITHDEBINFO)
      if(${flag_var} MATCHES "/MD")
        string(REGEX REPLACE "/MD" "/MT" ${flag_var} "${${flag_var}}")
      endif(${flag_var} MATCHES "/MD")
    endforeach(flag_var)
endmacro()

if(CMAKE_GENERATOR MATCHES "Visual Studio")
    set(CMAKE_CONFIGURATION_TYPES "Release" CACHE STRING "" FORCE)
endif()

if(OPENCV_DIR STREQUAL "" OR NOT EXISTS "${OPENCV_DIR}/OpenCVConfig.cmake")
    message(FATAL_ERROR "Set OPENCV_DIR to the directory containing OpenCVConfig.cmake.")
endif()

find_package(OpenCV REQUIRED PATHS ${OPENCV_DIR} NO_DEFAULT_PATH)
include_directories(${OpenCV_INCLUDE_DIRS})

# Feature binaries (IMAOFT01 v2) deflate their payloads. The OpenCV build in this
# repository already compiles zlib as a third-party dependency, so its static
# library and header are reused rather than adding a second copy of zlib.
find_package(ZLIB QUIET)
if(ZLIB_FOUND)
    set(IMAO_ZLIB_INCLUDE_DIRS ${ZLIB_INCLUDE_DIRS})
    set(IMAO_ZLIB_LIBRARIES ${ZLIB_LIBRARIES})
else()
    set(_opencvRoot "${CMAKE_SOURCE_DIR}/third_party/build/opencv-4.11.0")
    # zlib.h is in the OpenCV source tree and zconf.h is generated into the build
    # tree, so both directories go on the include path in that order.
    if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/src/opencv-4.11.0/3rdparty/zlib/zlib.h" AND
       EXISTS "${_opencvRoot}/3rdparty/zlib/zconf.h" AND
       EXISTS "${_opencvRoot}/3rdparty/lib/zlib.lib")
        set(IMAO_ZLIB_INCLUDE_DIRS
            "${CMAKE_SOURCE_DIR}/third_party/src/opencv-4.11.0/3rdparty/zlib"
            "${_opencvRoot}/3rdparty/zlib")
        set(IMAO_ZLIB_LIBRARIES "${_opencvRoot}/3rdparty/lib/zlib.lib")
    endif()
endif()
if(NOT IMAO_ZLIB_LIBRARIES OR NOT IMAO_ZLIB_INCLUDE_DIRS)
    message(FATAL_ERROR
        "zlib is required for IMAOFT01 v2 feature binaries. Configure with -DZLIB_ROOT, or keep the "
        "OpenCV build under third_party/build/opencv-4.11.0 that carries 3rdparty/lib/zlib.lib.")
endif()
include_directories(${IMAO_ZLIB_INCLUDE_DIRS})

add_definitions("/DUNICODE" "/D_UNICODE")
set(FLAG_OPENMP "/openmp")
set(CMAKE_C_FLAGS_DEBUG   "${CMAKE_C_FLAGS_DEBUG} /bigobj ${FLAG_OPENMP}")
set(CMAKE_C_FLAGS_RELEASE  "${CMAKE_C_FLAGS_RELEASE} /bigobj ${FLAG_OPENMP}")
set(CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO} /bigobj ${FLAG_OPENMP}")
set(CMAKE_CXX_FLAGS_DEBUG  "${CMAKE_CXX_FLAGS_DEBUG} /bigobj ${FLAG_OPENMP}")
set(CMAKE_CXX_FLAGS_RELEASE   "${CMAKE_CXX_FLAGS_RELEASE} /bigobj ${FLAG_OPENMP}")
set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO} /bigobj ${FLAG_OPENMP}")

safe_set_static_flag()
add_definitions(-DSTATIC_LIB)
add_definitions(-DYAML_CPP_STATIC_DEFINE)

message("cmake c debug flags " ${CMAKE_C_FLAGS_DEBUG})
message("cmake c release flags " ${CMAKE_C_FLAGS_RELEASE})
message("cmake cxx debug flags " ${CMAKE_CXX_FLAGS_DEBUG})
message("cmake cxx release flags " ${CMAKE_CXX_FLAGS_RELEASE})

include_directories("${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann")
include_directories("${CMAKE_SOURCE_DIR}/IMao-Core/packages/Microsoft.Windows.ImplementationLibrary.1.0.240803.1/include")
include_directories("${CMAKE_SOURCE_DIR}/IMao-Core/packages/robmikh.common.0.0.23-beta/include")

# 核心库仅依赖系统库、OpenCV 与 zlib（已彻底移除旧 PaddleOCR/MKL/oneDNN 依赖）
set(DEPS
    libcmt shlwapi
    Windowscodecs.lib windowsapp.lib dwmapi.lib d3d11.lib shlwapi.lib bcrypt.lib
    ${OpenCV_LIBS}
    ${IMAO_ZLIB_LIBRARIES}
)

file(GLOB_RECURSE CppFiles CONFIGURE_DEPENDS
    "IMao-Core/src/*.cpp"
    "IMao-Core/src/App/*.cpp"
    "IMao-Core/src/Base/*.cpp"
    "IMao-Core/src/Coordinate/*.cpp"
    "IMao-Core/src/Feature/*.cpp"
    "IMao-Core/src/ImageProcessing/*.cpp"
    "IMao-Core/src/ImguiDraw/*.cpp"
    "IMao-Core/src/WindowsCapture/*.cpp"
)

file(GLOB_RECURSE HppFiles CONFIGURE_DEPENDS
    "IMao-Core/src/*.h"
    "IMao-Core/src/App/*.h"
    "IMao-Core/src/Base/*.h"
    "IMao-Core/src/Coordinate/*.h"
    "IMao-Core/src/Feature/*.h"
    "IMao-Core/src/ImageProcessing/*.h"
    "IMao-Core/src/ImguiDraw/*.h"
    "IMao-Core/src/WindowsCapture/*.h"
)

file(GLOB_RECURSE ResourceFiles CONFIGURE_DEPENDS
    "IMao-Core/src/*.rc"
    "IMao-Core/src/Resource/*.json"
)
list(FILTER CppFiles EXCLUDE REGEX "[/\\\\]CoreHost[/\\\\].*\\.cpp$")
# Main.cpp is an old standalone debug entry point.  The production executable
# uses CoreHostMain.cpp exclusively so it owns the pipe lifecycle.
list(FILTER CppFiles EXCLUDE REGEX "[/\\\\]Main\\.cpp$")

# Every file under Resource/ is a dependency of the resource script. The scene point data used to be
# listed by hand as well, because rc.exe does not report the JSON files it embedded as Ninja
# dependencies and a stale DLL was the result. Nothing from Resource/ is embedded any more except one
# icon, so the glob below is the whole dependency set.
file(GLOB_RECURSE EmbeddedResourceInputs CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/IMao-Core/src/Resource/*")
set_property(SOURCE "${CMAKE_SOURCE_DIR}/IMao-Core/src/IMao-Core.rc" APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/IMao-Core/src/resource.h" ${EmbeddedResourceInputs})

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR}/IMao-Core/src PREFIX "" FILES ${CppFiles} ${HppFiles} ${ResourceFiles})

add_executable(${DEMO_NAME}
    ${CppFiles} ${HppFiles} ${ResourceFiles}
    "${CMAKE_SOURCE_DIR}/IMao-Core/src/CoreHost/CoreHostMain.cpp"
    "${CMAKE_SOURCE_DIR}/IMao-Core/src/CoreHost/Guide/NativeGuide.cpp"
)

# WinUI owns controller polling. Keep the bundled ImGui backend from reading
# the same physical controller outside the contextual command router.
set_property(SOURCE "${CMAKE_SOURCE_DIR}/IMao-Core/src/Base/imgui_dx11/imgui_impl_win32.cpp"
    APPEND PROPERTY COMPILE_DEFINITIONS IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)

if(IMAO_ENABLE_DIAGNOSTICS)
    target_compile_definitions(${DEMO_NAME} PRIVATE IMAO_ENABLE_DIAGNOSTICS=1)
endif()

if(IMAO_ALLOW_XML_FEATURE_FALLBACK OR IMAO_ENABLE_DIAGNOSTICS)
    target_compile_definitions(${DEMO_NAME} PRIVATE IMAO_ALLOW_XML_FEATURE_FALLBACK=1)
endif()

set_target_properties(${DEMO_NAME} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG> 
)

target_include_directories(${DEMO_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_link_libraries(${DEMO_NAME} PRIVATE ${DEPS} windowscodecs ole32 shell32 winhttp gdi32 dwmapi bcrypt dxgi d3dcompiler)

# Keep the profiling host and its matching symbols out of normal builds and release payloads.
option(IMAO_MEMORY_PROFILE "Build a separate optimized CoreHost with local allocation diagnostics" OFF)
if(IMAO_MEMORY_PROFILE)
    set_target_properties(${DEMO_NAME} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/profile/$<CONFIG>"
        PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/profile/$<CONFIG>"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/profile/$<CONFIG>")
    target_sources(${DEMO_NAME} PRIVATE IMao-Core/src/CoreHost/MemoryProfile.cpp)
    target_link_libraries(${DEMO_NAME} PRIVATE dbghelp.lib)
    target_compile_options(${DEMO_NAME} PRIVATE /Z7)
    target_compile_definitions(${DEMO_NAME} PRIVATE IMAO_MEMORY_PROFILE=1)
    target_link_options(${DEMO_NAME} PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF /INCREMENTAL:NO /PDBALTPATH:IMao-CoreHost.pdb)
endif()

if(IMAO_GENERATE_LINK_MAP)
    target_link_options(${DEMO_NAME} PRIVATE "/MAP:${CMAKE_SOURCE_DIR}/x64/$<CONFIG>/IMao-CoreHost.map")
endif()

# Builds a small, reproducible helper for converting Kuro's public 1024px map
# tiles directly into this project's World-coordinate SURF database.  Keeping
# this independent from IMao-Core avoids the old temporary 40k x 40k mosaic.
add_executable(KuroMapFeatureBuilder
    tools/KuroMapFeatureBuilder/main.cpp
)
set_target_properties(KuroMapFeatureBuilder PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_link_libraries(KuroMapFeatureBuilder PRIVATE ${OpenCV_LIBS} bcrypt.lib)

# Standalone game-capture helper for collecting calibration pairs and short
# movement clips.  It reuses the same BitBlt/PrintWindow capture route as the
# overlay, but deliberately does not initialize OCR, feature matching or the
# overlay itself.
add_executable(IMaoCaptureAssistant
    tools/CaptureAssistant/main.cpp
    IMao-Core/src/WindowsCapture/BitBltCapture/BitBltCapture.cpp
)
set_target_properties(IMaoCaptureAssistant PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoCaptureAssistant PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/IMao-Core/src)
target_link_libraries(IMaoCaptureAssistant PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} user32.lib gdi32.lib mfplat.lib mfreadwrite.lib mfuuid.lib)

add_executable(IMaoFeatureConverter
    IMao-Core/tools/FeatureConverter/main.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
)
set_target_properties(IMaoFeatureConverter PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoFeatureConverter PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann
)
target_link_libraries(IMaoFeatureConverter PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib psapi.lib)

# Rewrites shipped feature binaries from the legacy float32 encoding to the
# quantized one in place. The packs do not ship the XML their features were built
# from, so re-encoding the binary is the only way to move them without rebuilding
# every pack from tiles.
add_executable(IMaoFeatureMigrate
    IMao-Core/tools/FeatureMigrate/main.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
)
set_target_properties(IMaoFeatureMigrate PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoFeatureMigrate PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann
)
target_link_libraries(IMaoFeatureMigrate PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib psapi.lib)

# Regenerates a feature binary's sidecar manifest from the binary's own header, so the
# machine-readable record of a pack cannot drift from the file it describes.
add_executable(IMaoFeatureSidecar
    IMao-Core/tools/FeatureSidecar/main.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
)
set_target_properties(IMaoFeatureSidecar PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoFeatureSidecar PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann
)
target_link_libraries(IMaoFeatureSidecar PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib psapi.lib)

# Offline calibration probe for the layered-floor ("分层地图") classifier. It reads the
# per-floor sidecar index a region pack carries and reports which floor a captured minimap
# votes for, so the thresholds are set from real frames before the runtime depends on them.
add_executable(IMaoLayeredFloorProbe
    IMao-Core/tools/LayeredFloorProbe/main.cpp
    IMao-Core/src/Feature/LayeredFloorIndex.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
)
set_target_properties(IMaoLayeredFloorProbe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoLayeredFloorProbe PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann
)
target_link_libraries(IMaoLayeredFloorProbe PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib psapi.lib)

add_executable(IMaoVisualIndexBuilder
    IMao-Core/tools/VisualIndexBuilder/main.cpp
    IMao-Core/src/Feature/VisualIndex/MapVisualIndex.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
    IMao-Core/src/Feature/Match/FeatureMatch.cpp
    IMao-Core/src/Feature/KuroTileFeaturePack.cpp
    IMao-Core/src/Feature/CandidateFeaturePack.cpp
    IMao-Core/src/Coordinate/locationCalculator/MapCoordinate.cpp
    IMao-Core/src/Coordinate/locationCalculator/RelativeCoordinates.cpp
    IMao-Core/src/Coordinate/locationCalculator/ScreenCoordinate.cpp
    IMao-Core/src/ImageProcessing/ImageProcessing.cpp
    IMao-Core/src/util.cpp
)
set_target_properties(IMaoVisualIndexBuilder PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoVisualIndexBuilder PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann
)
target_link_libraries(IMaoVisualIndexBuilder PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib dwmapi.lib psapi.lib)

# Checks that a layout's registered tile packs load and that their visual shards
# merge into one vocabulary, without a base world pack. The whole-tree regression
# tool requires that base pack, which this project retired, so this is the only way
# to exercise the shipping layout's pack loop offline.
add_executable(IMaoPackMergeProbe
    IMao-Core/tools/PackMergeProbe/main.cpp
    IMao-Core/src/Feature/VisualIndex/MapVisualIndex.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
    IMao-Core/src/Feature/Match/FeatureMatch.cpp
    IMao-Core/src/Feature/KuroTileFeaturePack.cpp
    IMao-Core/src/Feature/CandidateFeaturePack.cpp
    IMao-Core/src/Coordinate/locationCalculator/MapCoordinate.cpp
    IMao-Core/src/Coordinate/locationCalculator/RelativeCoordinates.cpp
    IMao-Core/src/Coordinate/locationCalculator/ScreenCoordinate.cpp
    IMao-Core/src/ImageProcessing/ImageProcessing.cpp
    IMao-Core/src/util.cpp
)
set_target_properties(IMaoPackMergeProbe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoPackMergeProbe PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann
)
target_link_libraries(IMaoPackMergeProbe PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib dwmapi.lib psapi.lib)

add_executable(IMaoVisualIndexProbe
    IMao-Core/tools/VisualIndexProbe/main.cpp
    IMao-Core/src/Feature/VisualIndex/MapVisualIndex.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
    IMao-Core/src/Feature/Match/FeatureMatch.cpp
    IMao-Core/src/Feature/KuroTileFeaturePack.cpp
    IMao-Core/src/Feature/CandidateFeaturePack.cpp
    IMao-Core/src/Coordinate/locationCalculator/MapCoordinate.cpp
    IMao-Core/src/Coordinate/locationCalculator/RelativeCoordinates.cpp
    IMao-Core/src/Coordinate/locationCalculator/ScreenCoordinate.cpp
    IMao-Core/src/ImageProcessing/ImageProcessing.cpp
    IMao-Core/src/util.cpp
)
set_target_properties(IMaoVisualIndexProbe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoVisualIndexProbe PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann
)
target_link_libraries(IMaoVisualIndexProbe PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib dwmapi.lib psapi.lib)

# Strips the shared vocabulary out of a region pack's visual index and requires the result to
# reload into a byte-identical index. Verification by default; --apply rewrites the pack.
add_executable(IMaoVisualIndexRepack
    IMao-Core/tools/VisualIndexRepack/main.cpp
    IMao-Core/src/Feature/VisualIndex/MapVisualIndex.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
    IMao-Core/src/Feature/Match/FeatureMatch.cpp
    IMao-Core/src/Coordinate/locationCalculator/MapCoordinate.cpp
    IMao-Core/src/Coordinate/locationCalculator/RelativeCoordinates.cpp
    IMao-Core/src/Coordinate/locationCalculator/ScreenCoordinate.cpp
    IMao-Core/src/ImageProcessing/ImageProcessing.cpp
    IMao-Core/src/util.cpp
)
set_target_properties(IMaoVisualIndexRepack PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoVisualIndexRepack PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann
)
target_link_libraries(IMaoVisualIndexRepack PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib dwmapi.lib psapi.lib)

add_executable(IMaoOptimizationTests
    IMao-Core/tests/OptimizationTests.cpp
    IMao-Core/src/App/ScreenMotionTracker.cpp
    IMao-Core/src/App/MapUiStateController.cpp
    IMao-Core/src/App/MapUiVisualDetector.cpp
    IMao-Core/src/App/MapViewportPredictor.cpp
    IMao-Core/src/App/WorldSearchPrior.cpp
    IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CoordinateCandidate.cpp
    IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CoordinateRecoveryController.cpp
    IMao-Core/src/Coordinate/VisualLocalization/DenseMapConfirmer.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/VisualIndex/MapVisualIndex.cpp
    # NearbySelection asks LayeredMap for each marker's role, so this target needs the layered
    # state and everything it pulls in. Without them the target stopped linking when the two
    # were connected, which is why the suite was missing its optimization tests.
    IMao-Core/src/Runtime/LayeredMapState.cpp
    IMao-Core/src/Runtime/StructuredLogger.cpp
    IMao-Core/src/Diagnostics/Diagnostics.cpp
    IMao-Core/src/Feature/LayeredFloorIndex.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
)
set_target_properties(IMaoOptimizationTests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoOptimizationTests PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann)
target_compile_definitions(IMaoOptimizationTests PRIVATE IMAO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(IMaoOptimizationTests PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib user32.lib psapi.lib)

enable_testing()

add_executable(IMaoOcrRuntimeStatusTests
    IMao-Core/tests/OcrRuntimeStatusTests.cpp
    IMao-Core/src/Runtime/RuntimeStatus.cpp)
add_test(NAME IMaoOcrRuntimeStatusTests COMMAND IMaoOcrRuntimeStatusTests)
add_executable(IMaoCoordinateFieldTests
    IMao-Core/tests/CoordinateFieldTests.cpp
    IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CtcCoordinateRecognizer.cpp
    IMao-Core/src/Diagnostics/Diagnostics.cpp
    IMao-Core/src/Runtime/RuntimeStatus.cpp
    IMao-Core/src/Runtime/StructuredLogger.cpp)
target_include_directories(IMaoCoordinateFieldTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
target_compile_definitions(IMaoCoordinateFieldTests PRIVATE NOMINMAX)
target_link_libraries(IMaoCoordinateFieldTests PRIVATE ${DEPS})
set_target_properties(IMaoCoordinateFieldTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
foreach(profile IN ITEMS standard cloud)
    add_test(NAME IMaoCoordinateFieldTests_${profile} COMMAND IMaoCoordinateFieldTests
        "${CMAKE_SOURCE_DIR}/Assets/models/coordinate-ctc")
    set_tests_properties(IMaoCoordinateFieldTests_${profile} PROPERTIES ENVIRONMENT "IMAO_OCR_PROFILE=${profile}")
endforeach()
add_executable(IMaoCoordinateRuntimeTests
    IMao-Core/tests/CoordinateRuntimeTests.cpp
    IMao-Core/src/Coordinate/IdentifyWorldCoordinates/IdentifyWorldCoordinates.cpp
    IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CtcCoordinateRecognizer.cpp
    IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CoordinateCandidate.cpp
    IMao-Core/src/Diagnostics/Diagnostics.cpp
    IMao-Core/src/Runtime/RuntimeStatus.cpp
    IMao-Core/src/Runtime/StructuredLogger.cpp)
target_include_directories(IMaoCoordinateRuntimeTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
target_compile_definitions(IMaoCoordinateRuntimeTests PRIVATE NOMINMAX)
target_link_libraries(IMaoCoordinateRuntimeTests PRIVATE ${DEPS})
set_target_properties(IMaoCoordinateRuntimeTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoCoordinateRuntimeTests COMMAND IMaoCoordinateRuntimeTests
    "${CMAKE_SOURCE_DIR}/Assets/models/coordinate-ctc"
    "${CMAKE_SOURCE_DIR}/Tests/MapUi/black-shores-gameplay.png" --snapshot)
add_test(NAME IMaoOptimizationTests COMMAND IMaoOptimizationTests)

add_executable(IMaoResourceSnapshotTests
    IMao-Core/tests/ResourceSnapshotTests.cpp
    IMao-Core/src/Runtime/ResourceSnapshotContext.cpp)
target_include_directories(IMaoResourceSnapshotTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
target_link_libraries(IMaoResourceSnapshotTests PRIVATE bcrypt.lib)
set_target_properties(IMaoResourceSnapshotTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoResourceSnapshotTests COMMAND IMaoResourceSnapshotTests)

add_executable(IMaoMarkerCatalogTests IMao-Core/tests/MarkerCatalogTests.cpp)
target_include_directories(IMaoMarkerCatalogTests PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann)
set_target_properties(IMaoMarkerCatalogTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
target_link_libraries(IMaoMarkerCatalogTests PRIVATE bcrypt.lib user32.lib)
add_test(NAME IMaoMarkerCatalogTests COMMAND IMaoMarkerCatalogTests)

add_executable(IMaoDirectionTests
    IMao-Core/tests/DirectionTests.cpp
    IMao-Core/src/Runtime/MarkerElevation.cpp
    IMao-Core/src/Coordinate/CameraHeading.cpp)
target_include_directories(IMaoDirectionTests PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann)
target_compile_definitions(IMaoDirectionTests PRIVATE NOMINMAX)
target_link_libraries(IMaoDirectionTests PRIVATE ${DEPS} bcrypt.lib user32.lib)
set_target_properties(IMaoDirectionTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoDirectionTests COMMAND IMaoDirectionTests)

# The local CPU-only opencv_world omits video. Build its matching LK
# implementation into the host without replacing the shared runtime.
set(anchor_video "${CMAKE_SOURCE_DIR}/third_party/src/opencv-${OpenCV_VERSION}/modules/video")
set(anchor_gen "${CMAKE_CURRENT_BINARY_DIR}/anchor-cpu")
file(MAKE_DIRECTORY "${anchor_gen}")
file(CONFIGURE OUTPUT "${anchor_gen}/opencl_kernels_video.hpp" CONTENT
    "#include <opencv2/core/opencl/ocl_defs.hpp>\n#ifdef HAVE_OPENCL\n#error Anchor tracking needs the CPU-only OpenCV build\n#endif\n")
add_library(IMaoAnchorLK STATIC "${anchor_video}/src/lkpyramid.cpp")
target_compile_definitions(IMaoAnchorLK PRIVATE __OPENCV_BUILD NOMINMAX)
target_include_directories(IMaoAnchorLK PRIVATE "${anchor_gen}" "${anchor_video}/include")
add_library(IMaoAnchorVision STATIC IMao-Core/tools/MouseCamera/VisualPitch.cpp
    IMao-Core/tools/MouseCamera/PanTracker.cpp
    IMao-Core/tools/MouseCamera/WindowTracker.cpp
    IMao-Core/tools/MouseCamera/SceneMotion.cpp)
target_include_directories(IMaoAnchorVision PRIVATE "${anchor_video}/include" IMao-Core/src)
target_compile_definitions(IMaoAnchorVision PRIVATE NOMINMAX)
target_link_libraries(IMaoAnchorVision PRIVATE IMaoAnchorLK ${OpenCV_LIBS})
target_link_libraries(${DEMO_NAME} PRIVATE IMaoAnchorVision)
add_executable(IMaoVisualPitchTests IMao-Core/tests/VisualPitchTests.cpp)
target_compile_definitions(IMaoVisualPitchTests PRIVATE NOMINMAX)
target_include_directories(IMaoVisualPitchTests PRIVATE IMao-Core/src)
target_link_libraries(IMaoVisualPitchTests PRIVATE IMaoAnchorVision ${OpenCV_LIBS})
add_test(NAME IMaoVisualPitchTests COMMAND IMaoVisualPitchTests)
add_executable(IMaoWindowTrackerTests IMao-Core/tests/WindowTrackerTests.cpp)
target_compile_definitions(IMaoWindowTrackerTests PRIVATE NOMINMAX)
target_include_directories(IMaoWindowTrackerTests PRIVATE IMao-Core/src)
target_link_libraries(IMaoWindowTrackerTests PRIVATE IMaoAnchorVision ${OpenCV_LIBS})
add_test(NAME IMaoWindowTrackerTests COMMAND IMaoWindowTrackerTests)

add_executable(IMaoMarkerIdentityIndexTests IMao-Core/tests/MarkerIdentityIndexTests.cpp)
set_target_properties(IMaoMarkerIdentityIndexTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
target_include_directories(IMaoMarkerIdentityIndexTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann)
add_test(NAME IMaoMarkerIdentityIndexTests COMMAND IMaoMarkerIdentityIndexTests)

add_executable(IMaoMarkerTests IMao-Core/tests/MarkerTests.cpp)
target_include_directories(IMaoMarkerTests PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann)
set_target_properties(IMaoMarkerTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoMarkerTests COMMAND IMaoMarkerTests)

# Link the real nearby filter and projection. Only the application's selected-data /
# ledger boundary and diagnostic sinks are supplied by this isolated fixture.
add_executable(IMaoMinimapFilterTests
    IMao-Core/tests/MinimapFilterTests.cpp
    IMao-Core/src/ImguiDraw/Items/DrawItemOnMinMapFilter.cpp
    IMao-Core/src/Coordinate/locationCalculator/ScreenCoordinate.cpp
    IMao-Core/src/util.cpp)
target_include_directories(IMaoMinimapFilterTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
target_compile_options(IMaoMinimapFilterTests PRIVATE /Gy)
target_link_options(IMaoMinimapFilterTests PRIVATE /OPT:REF)
target_link_libraries(IMaoMinimapFilterTests PRIVATE ${OpenCV_LIBS} user32.lib dwmapi.lib windowsapp.lib)
set_target_properties(IMaoMinimapFilterTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoMinimapFilterTests COMMAND IMaoMinimapFilterTests)

# The layered marker rules depend on two id spaces that are easy to confuse, so the mapping
# is pinned here rather than only by playing the game.
add_executable(IMaoLayeredMapTests
    IMao-Core/tests/LayeredMapTests.cpp
    IMao-Core/src/Runtime/LayeredMapState.cpp
    IMao-Core/src/Runtime/StructuredLogger.cpp
    IMao-Core/src/Diagnostics/Diagnostics.cpp
    IMao-Core/src/Feature/LayeredFloorIndex.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
)
target_include_directories(IMaoLayeredMapTests PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann)
set_target_properties(IMaoLayeredMapTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
target_link_libraries(IMaoLayeredMapTests PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib psapi.lib)
add_test(NAME IMaoLayeredMapTests COMMAND IMaoLayeredMapTests)

add_executable(IMaoRoutePlanningTests IMao-Core/tests/RoutePlanningTests.cpp)
# The source tree is passed in because CTest may run the binary from the build directory, and this
# suite reads a fixture that has to come from the tree rather than from wherever it was started.
target_compile_definitions(IMaoRoutePlanningTests PRIVATE
    IMAO_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(IMaoRoutePlanningTests PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann)
set_target_properties(IMaoRoutePlanningTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoRoutePlanningTests COMMAND IMaoRoutePlanningTests)

# The hand-drawn draft and the legacy-route import are pure logic: no map data, no marker store,
# no IPC. Kept as its own binary so the feature's rules can be read and run on their own.
add_executable(IMaoHandDrawnRouteTests IMao-Core/tests/HandDrawnRouteTests.cpp
    # CPU-only draw data verifies badge bounds and completion opacity without a game or GPU.
    IMao-Core/src/Base/imgui_dx11/imgui.cpp
    IMao-Core/src/Base/imgui_dx11/imgui_draw.cpp
    IMao-Core/src/Base/imgui_dx11/imgui_tables.cpp
    IMao-Core/src/Base/imgui_dx11/imgui_widgets.cpp)
target_include_directories(IMaoHandDrawnRouteTests PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann)
set_target_properties(IMaoHandDrawnRouteTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoHandDrawnRouteTests COMMAND IMaoHandDrawnRouteTests)

# Exercise the actual worker, command handling and atomic store with isolated
# marker data. This test-only macro is never enabled on the production host.
add_executable(IMaoRoutePlanningServiceTests EXCLUDE_FROM_ALL
    IMao-Core/tests/RoutePlanningServiceTests.cpp
    IMao-Core/src/Runtime/RoutePlanningService.cpp)
target_compile_definitions(IMaoRoutePlanningServiceTests PRIVATE IMAO_ROUTE_SERVICE_TEST)
target_include_directories(IMaoRoutePlanningServiceTests PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann)
target_link_libraries(IMaoRoutePlanningServiceTests PRIVATE bcrypt.lib user32.lib)
set_target_properties(IMaoRoutePlanningServiceTests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/out/auto-replan-native/$<0:>)

# Present-path probe. Not part of the program: it exists to answer whether a DirectComposition surface
# instead of the overlay's WS_EX_LAYERED colorkey window puts the game back on independent flip.
add_executable(IMaoOverlayPresentProbe
    IMao-Core/tools/OverlayPresentProbe/main.cpp
)
set_target_properties(IMaoOverlayPresentProbe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
# dcomp.lib and dwmapi.lib are the DirectComposition and DwmFlush imports; the rest are the Win32,
# D3D11 and D2D1 pieces the probe draws its block with.
target_link_libraries(IMaoOverlayPresentProbe PRIVATE dcomp.lib dwmapi.lib d3d11.lib dxgi.lib d2d1.lib user32.lib)

add_executable(IMaoVisualRegression
    IMao-Core/tools/VisualRegression/main.cpp
    IMao-Core/tools/VisualRegression/VideoReplay.cpp
    IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CtcCoordinateRecognizer.cpp
    IMao-Core/src/App/MapViewportPredictor.cpp
    IMao-Core/src/App/WorldSearchPrior.cpp
    IMao-Core/src/Runtime/LayeredMapState.cpp
    IMao-Core/src/Feature/LayeredFloorIndex.cpp
    IMao-Core/src/Coordinate/VisualLocalization/DenseMapConfirmer.cpp
    IMao-Core/src/Feature/Match/StreamingSurf.cpp
    IMao-Core/src/Feature/RuntimeFeatureRepository.cpp
    IMao-Core/src/Runtime/ResourceSnapshotContext.cpp
    IMao-Core/src/Runtime/RuntimeStatus.cpp
    IMao-Core/src/App/MapViewportLocalizer.cpp
    # The HUD probes, so --ui-probe can run them over recorded captures: a box and a threshold read
    # off one frame is exactly what a second frame disagrees with, and this is where the second frame
    # gets to vote.
    IMao-Core/src/App/MapUiVisualDetector.cpp
    IMao-Core/src/App/MapUiStateController.cpp
    IMao-Core/src/Coordinate/VisualLocalization/GlobalVisualLocalizer.cpp
    IMao-Core/src/Diagnostics/Diagnostics.cpp
    IMao-Core/src/Runtime/StructuredLogger.cpp
    IMao-Core/src/Feature/VisualIndex/MapVisualIndex.cpp
    IMao-Core/src/Feature/Processing/FeatureBinaryCodec.cpp
    IMao-Core/src/Feature/Processing/FeatureProcessing.cpp
    IMao-Core/src/Feature/Match/FeatureMatch.cpp
    IMao-Core/src/Feature/KuroTileFeaturePack.cpp
    IMao-Core/src/Feature/CandidateFeaturePack.cpp
    IMao-Core/src/Coordinate/locationCalculator/MapCoordinate.cpp
    IMao-Core/src/Coordinate/locationCalculator/RelativeCoordinates.cpp
    IMao-Core/src/Coordinate/locationCalculator/ScreenCoordinate.cpp
    IMao-Core/src/ImageProcessing/ImageProcessing.cpp
    IMao-Core/src/util.cpp
)
set_target_properties(IMaoVisualRegression PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoVisualRegression PRIVATE
    ${CMAKE_SOURCE_DIR}/IMao-Core/src
    ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann
)
target_compile_definitions(IMaoVisualRegression PRIVATE IMAO_VISUAL_REGRESSION)
target_link_libraries(IMaoVisualRegression PRIVATE ${OpenCV_LIBS} ${IMAO_ZLIB_LIBRARIES} bcrypt.lib windowsapp.lib dwmapi.lib psapi.lib)
add_test(NAME IMaoMultiSceneViewportTests COMMAND IMaoVisualRegression --scene-self-test)

add_executable(IMaoCoordinateRegression
    IMao-Core/tools/CoordinateRegression/main.cpp
    IMao-Core/src/Coordinate/IdentifyWorldCoordinates/IdentifyWorldCoordinates.cpp
    IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CtcCoordinateRecognizer.cpp
    IMao-Core/src/Coordinate/IdentifyWorldCoordinates/CoordinateCandidate.cpp
    IMao-Core/src/Diagnostics/Diagnostics.cpp
    IMao-Core/src/Runtime/RuntimeStatus.cpp
    IMao-Core/src/Runtime/StructuredLogger.cpp
    IMao-Core/src/util.cpp
)
set_target_properties(IMaoCoordinateRegression PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
)
target_include_directories(IMaoCoordinateRegression PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
target_link_libraries(IMaoCoordinateRegression PRIVATE ${DEPS})
include(IMao-Core/src/Coordinate/IdentifyWorldCoordinates/Spatial/FieldModel.cmake)
foreach(_reader IN ITEMS ${DEMO_NAME} IMaoCoordinateRuntimeTests IMaoCoordinateFieldTests
                         IMaoVisualRegression IMaoCoordinateRegression)
    target_link_libraries(${_reader} PRIVATE imao_coordinate_model)
    target_include_directories(${_reader} PRIVATE IMao-Core/packages/onnxruntime/include)
endforeach()
add_test(NAME IMaoCtcWorkerTests COMMAND IMaoCoordinateRegression --check-ctc-worker
    "${CMAKE_SOURCE_DIR}" "Tests/MapUi/black-shores-gameplay.png")

add_custom_command(TARGET ${DEMO_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_SOURCE_DIR}/Assets/Licenses/ViewportSURF.txt
            ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>/ViewportSURF-LICENSE.txt
        COMMAND ${CMAKE_COMMAND}
            -DIMAO_SOURCE_ASSETS=${CMAKE_SOURCE_DIR}/Assets
            -DIMAO_DESTINATION_ROOT=${CMAKE_SOURCE_DIR}/x64/$<CONFIG>
            -DIMAO_CONFIGURATION=$<CONFIG>
            -P ${CMAKE_SOURCE_DIR}/cmake/StageAssets.cmake
)

add_executable(IMaoViewportBudgetTests IMao-Core/tests/ViewportBudgetTests.cpp)
target_include_directories(IMaoViewportBudgetTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
set_target_properties(IMaoViewportBudgetTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoViewportBudgetTests COMMAND IMaoViewportBudgetTests)

add_executable(IMaoRuntimeMemoryProbe IMao-Core/tools/RuntimeMemoryProbe/main.cpp)
target_include_directories(IMaoRuntimeMemoryProbe PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
set_target_properties(IMaoRuntimeMemoryProbe PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
target_link_libraries(IMaoRuntimeMemoryProbe PRIVATE ${OpenCV_LIBS} psapi.lib)

add_executable(IMaoOwnedFlannTests IMao-Core/tests/OwnedFlannTests.cpp)
target_include_directories(IMaoOwnedFlannTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
set_target_properties(IMaoOwnedFlannTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
target_link_libraries(IMaoOwnedFlannTests PRIVATE ${OpenCV_LIBS})
add_test(NAME IMaoOwnedFlannTests COMMAND IMaoOwnedFlannTests)

add_executable(IMaoStreamingSurfTests IMao-Core/tests/StreamingSurfTests.cpp
    IMao-Core/src/Feature/Match/StreamingSurf.cpp)
target_include_directories(IMaoStreamingSurfTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
target_compile_definitions(IMaoStreamingSurfTests PRIVATE IMAO_TEST_SURF_CHUNK_CLAIM)
set_target_properties(IMaoStreamingSurfTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
target_link_libraries(IMaoStreamingSurfTests PRIVATE ${OpenCV_LIBS})
add_test(NAME IMaoStreamingSurfTests COMMAND IMaoStreamingSurfTests)

add_executable(IMaoViewportFreshnessTests IMao-Core/tests/ViewportFreshnessTests.cpp
    IMao-Core/src/App/MapViewportPredictor.cpp)
target_include_directories(IMaoViewportFreshnessTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
set_target_properties(IMaoViewportFreshnessTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
target_link_libraries(IMaoViewportFreshnessTests PRIVATE ${OpenCV_LIBS})
add_test(NAME IMaoViewportFreshnessTests COMMAND IMaoViewportFreshnessTests)

add_executable(IMaoCaptureCallbackLifetimeTests IMao-Core/tests/CaptureCallbackLifetimeTests.cpp)
target_include_directories(IMaoCaptureCallbackLifetimeTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
set_target_properties(IMaoCaptureCallbackLifetimeTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoCaptureCallbackLifetimeTests COMMAND IMaoCaptureCallbackLifetimeTests)

add_executable(IMaoClientCaptureGeometryTests IMao-Core/tests/ClientCaptureGeometryTests.cpp)
target_include_directories(IMaoClientCaptureGeometryTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
target_link_libraries(IMaoClientCaptureGeometryTests PRIVATE dwmapi user32)
set_target_properties(IMaoClientCaptureGeometryTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoClientCaptureGeometryTests COMMAND IMaoClientCaptureGeometryTests)

add_executable(IMaoWgcHdrTests IMao-Core/tests/WgcHdrTests.cpp
    IMao-Core/src/WindowsCapture/WindowsGraphicsCapture/WgcHdr.cpp)
target_include_directories(IMaoWgcHdrTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
target_link_libraries(IMaoWgcHdrTests PRIVATE windowsapp d3d11 dxgi d3dcompiler user32)
set_target_properties(IMaoWgcHdrTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoWgcHdrTests COMMAND IMaoWgcHdrTests)

# Headless WARP texture roundtrip: verifies CPU owner release and exact font
# pixels/geometry across renderer invalidation and recreation.
add_executable(IMaoFontTextureMemoryTests IMao-Core/tests/FontTextureMemoryTests.cpp
    IMao-Core/src/Base/imgui_dx11/imgui.cpp
    IMao-Core/src/Base/imgui_dx11/imgui_draw.cpp
    IMao-Core/src/Base/imgui_dx11/imgui_tables.cpp
    IMao-Core/src/Base/imgui_dx11/imgui_widgets.cpp
    IMao-Core/src/Base/imgui_dx11/imgui_impl_dx11.cpp)
target_include_directories(IMaoFontTextureMemoryTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src ${CMAKE_SOURCE_DIR}/IMao-Core/src/Base/imgui_dx11)
target_link_libraries(IMaoFontTextureMemoryTests PRIVATE d3d11.lib d3dcompiler.lib dxgi.lib)
set_target_properties(IMaoFontTextureMemoryTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoFontAssets COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_SOURCE_DIR}/Tests/FontAssets.cmake")
add_test(NAME IMaoFontTextureMemoryTests COMMAND IMaoFontTextureMemoryTests
    "${CMAKE_SOURCE_DIR}/x64/$<CONFIG>/Assets/Fonts/NotoSansSC-Regular.otf")
if(EXISTS "$ENV{SystemRoot}/Fonts/msyh.ttc")
    add_test(NAME IMaoSystemFontTextureMemoryTests COMMAND IMaoFontTextureMemoryTests "$ENV{SystemRoot}/Fonts/msyh.ttc")
endif()
add_executable(IMaoFrameStorageAccountingTests IMao-Core/tests/FrameStorageAccountingTests.cpp)
target_include_directories(IMaoFrameStorageAccountingTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src ${OpenCV_INCLUDE_DIRS})
target_link_libraries(IMaoFrameStorageAccountingTests PRIVATE ${OpenCV_LIBS})
set_target_properties(IMaoFrameStorageAccountingTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoFrameStorageAccountingTests COMMAND IMaoFrameStorageAccountingTests)

# Explicit opt-in integration check. A real interactive Windows session is
# needed, so neither normal builds nor CTest create a capture window.
add_executable(IMaoWgcLifecycleProbe EXCLUDE_FROM_ALL
    IMao-Core/tests/WgcLifecycleProbe.cpp
    IMao-Core/src/WindowsCapture/WindowsGraphicsCapture/CaptureSnapshot.cpp
    IMao-Core/src/WindowsCapture/WindowsGraphicsCapture/SimpleCapture.cpp
    IMao-Core/src/WindowsCapture/WindowsGraphicsCapture/WgcHdr.cpp
    IMao-Core/src/WindowsCapture/WindowsGraphicsCapture/DirtyRegionVisualizer.cpp
    IMao-Core/src/Runtime/StructuredLogger.cpp
    IMao-Core/src/Diagnostics/Diagnostics.cpp
    IMao-Core/src/Diagnostics/ReproCapture.cpp)
target_include_directories(IMaoWgcLifecycleProbe PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
target_link_libraries(IMaoWgcLifecycleProbe PRIVATE ${DEPS} dxgi.lib d3dcompiler.lib d2d1.lib psapi.lib)
target_link_options(IMaoWgcLifecycleProbe PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF /INCREMENTAL:NO)

add_executable(IMaoMappedDescriptorStorageTests IMao-Core/tests/MappedDescriptorStorageTests.cpp
    IMao-Core/src/Feature/Match/MappedDescriptorStorage.cpp)
target_include_directories(IMaoMappedDescriptorStorageTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src ${OpenCV_INCLUDE_DIRS})
target_link_libraries(IMaoMappedDescriptorStorageTests PRIVATE ${OpenCV_LIBS} psapi.lib bcrypt.lib windowsapp.lib)
set_target_properties(IMaoMappedDescriptorStorageTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoMappedDescriptorStorageTests COMMAND IMaoMappedDescriptorStorageTests)

add_executable(IMaoRuntimeIndexStorageTests IMao-Core/tests/RuntimeIndexStorageTests.cpp)
target_include_directories(IMaoRuntimeIndexStorageTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src ${OpenCV_INCLUDE_DIRS})
target_link_libraries(IMaoRuntimeIndexStorageTests PRIVATE ${OpenCV_LIBS})
set_target_properties(IMaoRuntimeIndexStorageTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoRuntimeIndexStorageTests COMMAND IMaoRuntimeIndexStorageTests)

# Keep CPU dispatch and the rest of the program on the baseline ISA.
# Only the isolated leaf kernels may emit AVX2 instructions. CoreHost globs both.
set(_surf_avx IMao-Core/src/Feature/Match/SurfDistancesAvx2.cpp)
set(_packed_avx IMao-Core/src/Feature/Match/PackedMomentsAvx2.cpp)
if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64)$")
    set_source_files_properties(${_surf_avx} ${_packed_avx} PROPERTIES COMPILE_OPTIONS "/arch:AVX2;/fp:precise")
endif()
target_sources(IMaoOptimizationTests PRIVATE ${_surf_avx})
target_sources(IMaoVisualRegression PRIVATE ${_surf_avx})
foreach(_packed_target IN ITEMS IMaoOptimizationTests IMaoVisualRegression IMaoRuntimeMemoryProbe IMaoOwnedFlannTests)
    target_sources(${_packed_target} PRIVATE ${_packed_avx})
endforeach()

# These tools compile production diagnostics/recognition sources directly.
foreach(_floor_target IN ITEMS IMaoOptimizationTests IMaoLayeredMapTests IMaoVisualRegression)
    target_sources(${_floor_target} PRIVATE IMao-Core/src/Feature/FloorDescriptorStorage.cpp
        IMao-Core/src/Feature/Match/MappedDescriptorStorage.cpp)
endforeach()

foreach(_repro_target IN ITEMS IMaoOptimizationTests
    IMaoCoordinateRuntimeTests IMaoCoordinateFieldTests IMaoLayeredMapTests IMaoVisualRegression IMaoCoordinateRegression)
    target_sources(${_repro_target} PRIVATE IMao-Core/src/Diagnostics/ReproCapture.cpp)
endforeach()
add_subdirectory(IMao-Core/tools/ReproCaptureTests)

add_executable(IMaoGapFillFilterTests IMao-Core/tests/GapFillFilterTests.cpp)
target_include_directories(IMaoGapFillFilterTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src ${CMAKE_SOURCE_DIR}/IMao-Core/packages/nlohmann)
set_target_properties(IMaoGapFillFilterTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoGapFillFilterTests COMMAND IMaoGapFillFilterTests)

add_executable(IMaoStateVisibilityTests IMao-Core/tests/StateVisibilityTests.cpp IMao-Core/src/App/MapUiVisualDetector.cpp IMao-Core/src/App/MapUiStateController.cpp)
target_include_directories(IMaoStateVisibilityTests PRIVATE "${CMAKE_SOURCE_DIR}/IMao-Core/src" ${OpenCV_INCLUDE_DIRS})
target_compile_definitions(IMaoStateVisibilityTests PRIVATE NOMINMAX IMAO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(IMaoStateVisibilityTests PRIVATE /source-charset:utf-8 /execution-charset:utf-8 /EHsc)
target_link_libraries(IMaoStateVisibilityTests PRIVATE ${OpenCV_LIBS})
add_test(NAME IMaoStateVisibilityTests COMMAND IMaoStateVisibilityTests)

add_executable(IMaoMinimapPlacementTests IMao-Core/tests/MinimapPlacementTests.cpp IMao-Core/src/App/ScreenMotionTracker.cpp)
target_include_directories(IMaoMinimapPlacementTests PRIVATE "IMao-Core/src" "IMao-Core/packages/nlohmann" ${OpenCV_INCLUDE_DIRS})
target_compile_definitions(IMaoMinimapPlacementTests PRIVATE NOMINMAX)
target_link_libraries(IMaoMinimapPlacementTests PRIVATE ${OpenCV_LIBS})
add_test(NAME IMaoMinimapPlacementTests COMMAND IMaoMinimapPlacementTests)

add_executable(IMaoPositionDisplayTests IMao-Core/tests/PositionDisplayTests.cpp)
add_test(NAME IMaoPositionDisplayTests COMMAND IMaoPositionDisplayTests)

# Browser capture uses UI Automation only for visible document/video geometry.
target_link_libraries(${DEMO_NAME} PRIVATE uiautomationcore oleaut32)
add_executable(IMaoGameCaptureTargetTests IMao-Core/tests/GameCaptureTargetTests.cpp
    IMao-Core/tests/BrowserCaptureRecoveryTests.cpp
    IMao-Core/src/WindowsCapture/BitBltCapture/BitBltCapture.cpp)
target_include_directories(IMaoGameCaptureTargetTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
target_link_libraries(IMaoGameCaptureTargetTests PRIVATE user32 gdi32 dwmapi windowsapp.lib ${OpenCV_LIBS})
set_target_properties(IMaoGameCaptureTargetTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/x64/$<CONFIG>)
add_test(NAME IMaoGameCaptureTargetTests COMMAND IMaoGameCaptureTargetTests)

add_executable(IMaoOverlayUiScaleTests IMao-Core/tests/OverlayUiScaleTests.cpp)
target_include_directories(IMaoOverlayUiScaleTests PRIVATE ${CMAKE_SOURCE_DIR}/IMao-Core/src)
add_test(NAME IMaoOverlayUiScaleTests COMMAND IMaoOverlayUiScaleTests)
