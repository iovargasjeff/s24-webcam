cmake_minimum_required(VERSION 3.26)
project(S24Webcam LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "S24 Webcam para PC requiere Windows 11.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT DEFINED S24_WIL_INCLUDE_DIR)
  message(FATAL_ERROR "Falta WIL. Ejecuta pc\\build.ps1 para restaurar las dependencias fijadas.")
endif()

set(_sdk_include "$ENV{WindowsSdkDir}Include/$ENV{WindowsSDKVersion}")
if(NOT EXISTS "${_sdk_include}/cppwinrt/winrt/base.h")
  message(FATAL_ERROR "No se encontró C++/WinRT en ${_sdk_include}. Ejecuta desde pc\\build.ps1.")
endif()

add_library(s24_vcam SHARED
  virtual_camera/source/VirtualCameraMediaSource.def
  virtual_camera/source/dllmain.cpp
  virtual_camera/source/EventHandler.cpp
  virtual_camera/source/pch.cpp
  virtual_camera/source/SimpleFrameGenerator.cpp
  virtual_camera/source/SimpleMediaSource.cpp
  virtual_camera/source/SimpleMediaStream.cpp
  virtual_camera/source/VirtualCameraMediaSourceActivate.cpp
  virtual_camera/source/winrtCommon.cpp
  src/SharedFrame.cpp
)
target_include_directories(s24_vcam PRIVATE
  "${S24_WIL_INCLUDE_DIR}"
  "${_sdk_include}/cppwinrt"
  "${CMAKE_CURRENT_SOURCE_DIR}/virtual_camera/source"
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_definitions(s24_vcam PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(s24_vcam PRIVATE /W4 /permissive- /EHsc /utf-8)
target_link_libraries(s24_vcam PRIVATE mfplat mf mfuuid mfsensorgroup windowsapp advapi32)
set_target_properties(s24_vcam PROPERTIES OUTPUT_NAME "S24VirtualCamera" MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(s24_webcam WIN32
  src/main.cpp
  src/App.cpp
  src/GpuPreview.cpp
  src/VirtualCameraOutput.cpp
  src/AdbClient.cpp
  src/ControlChannel.cpp
  src/H264Decoder.cpp
  src/SharedFrame.cpp
  src/VideoProtocol.cpp
  src/VirtualCameraRegistration.cpp
)
target_include_directories(s24_webcam PRIVATE
  "${S24_WIL_INCLUDE_DIR}"
  "${_sdk_include}/cppwinrt"
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_definitions(s24_webcam PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX WINVER=0x0A00 _WIN32_WINNT=0x0A00)
target_compile_options(s24_webcam PRIVATE /W4 /permissive- /EHsc /utf-8)
target_link_libraries(s24_webcam PRIVATE d3d11 dxgi ws2_32 mfplat mf mfuuid mfreadwrite mfsensorgroup ole32 windowsapp shlwapi advapi32)
set_target_properties(s24_webcam PROPERTIES OUTPUT_NAME "S24Webcam" MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_dependencies(s24_webcam s24_vcam)
add_custom_command(TARGET s24_webcam POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:s24_vcam> $<TARGET_FILE_DIR:s24_webcam>
)

enable_testing()
add_executable(s24_camera_probe tests/camera_probe.cpp src/SharedFrame.cpp)
target_include_directories(s24_camera_probe PRIVATE include)
target_compile_definitions(s24_camera_probe PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(s24_camera_probe PRIVATE mfplat mf mfuuid mfreadwrite ole32 advapi32)
add_dependencies(s24_camera_probe s24_vcam)
foreach(fps IN ITEMS 30 60)
  foreach(format IN ITEMS nv12 rgb)
    add_test(NAME camera_${format}_${fps} COMMAND s24_camera_probe --direct 90 ${fps} ${format})
    set_tests_properties(camera_${format}_${fps} PROPERTIES RUN_SERIAL TRUE TIMEOUT 15)
  endforeach()
endforeach()
add_executable(s24_live_video tests/live_video.cpp src/SharedFrame.cpp src/GpuPreview.cpp src/VirtualCameraOutput.cpp src/ControlChannel.cpp src/H264Decoder.cpp src/VideoProtocol.cpp)
target_include_directories(s24_live_video PRIVATE include src "${S24_WIL_INCLUDE_DIR}")
target_compile_definitions(s24_live_video PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(s24_live_video PRIVATE d3d11 dxgi ws2_32 mfplat mf mfuuid ole32 advapi32)
add_executable(s24_protocol_tests tests/protocol_tests.cpp src/VideoProtocol.cpp)
target_include_directories(s24_protocol_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_definitions(s24_protocol_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(s24_protocol_tests PRIVATE /W4 /permissive- /EHsc /utf-8)
add_test(NAME protocol_framing COMMAND s24_protocol_tests)
