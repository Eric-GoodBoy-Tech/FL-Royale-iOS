cmake_minimum_required(VERSION 3.22)

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(CMAKE_OSX_DEPLOYMENT_TARGET "17.0" CACHE STRING "Minimum iOS version")
endif()

project(FLRoyaleIOS LANGUAGES C CXX OBJC OBJCXX)

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  find_library(FLROYALE_UI_FRAMEWORK UIKit REQUIRED)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  find_library(FLROYALE_UI_FRAMEWORK AppKit REQUIRED)
else()
  message(FATAL_ERROR "The port components require the macOS or iOS SDK.")
endif()
find_library(FLROYALE_FOUNDATION_FRAMEWORK Foundation REQUIRED)

set(probe_dir src/probe/src)
add_library(flroyale_port STATIC
  ${probe_dir}/probe_battle_picker_bridge.cpp
  ${probe_dir}/probe_battle_picker_host.mm
  ${probe_dir}/probe_control_receive.cpp
  ${probe_dir}/probe_image_digest.cpp
  ${probe_dir}/probe_log.cpp
  ${probe_dir}/probe_native_touch.cpp
  ${probe_dir}/probe_sha256.cpp
  ${probe_dir}/probe_stage.cpp
)
target_compile_features(flroyale_port PUBLIC cxx_std_17)
set_target_properties(flroyale_port PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED YES)
target_include_directories(flroyale_port PUBLIC ${probe_dir})
target_link_libraries(flroyale_port PUBLIC "${FLROYALE_FOUNDATION_FRAMEWORK}" "${FLROYALE_UI_FRAMEWORK}")

set(shim_dir src/shim/src)
add_library(flroyale_bionic_shim STATIC
  ${shim_dir}/shim_asset.c
  ${shim_dir}/shim_cxa_guard.c
  ${shim_dir}/shim_dl.c
  ${shim_dir}/shim_egl.c
  ${shim_dir}/shim_epoll.c
  ${shim_dir}/shim_libc.c
  ${shim_dir}/shim_log.c
)
target_compile_features(flroyale_bionic_shim PRIVATE c_std_11)
target_include_directories(flroyale_bionic_shim PUBLIC src/shim/include)

option(FLROYALE_BUILD_PYTHON_BRIDGE "Build the Objective-C runtime and CPython module" OFF)
set(FLROYALE_PYTHON_FRAMEWORK "" CACHE PATH "Python.framework for the selected iOS SDK and architectures")
set(FLROYALE_ONNXRUNTIME_FRAMEWORK "" CACHE PATH "Optional onnxruntime.framework for the selected SDK and architectures")

if(FLROYALE_ONNXRUNTIME_FRAMEWORK AND NOT FLROYALE_BUILD_PYTHON_BRIDGE)
  message(FATAL_ERROR "Set FLROYALE_BUILD_PYTHON_BRIDGE=ON to build the ONNX Runtime bridge.")
endif()

if(FLROYALE_BUILD_PYTHON_BRIDGE)
  if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    if(NOT FLROYALE_PYTHON_FRAMEWORK OR
       NOT EXISTS "${FLROYALE_PYTHON_FRAMEWORK}/Headers/Python.h" OR
       NOT EXISTS "${FLROYALE_PYTHON_FRAMEWORK}/Python")
      message(FATAL_ERROR "Set FLROYALE_PYTHON_FRAMEWORK to a Python.framework slice for this SDK.")
    endif()
    add_library(flroyale_cpython UNKNOWN IMPORTED)
    set_target_properties(flroyale_cpython PROPERTIES
      IMPORTED_LOCATION "${FLROYALE_PYTHON_FRAMEWORK}/Python"
      INTERFACE_INCLUDE_DIRECTORIES "${FLROYALE_PYTHON_FRAMEWORK}/Headers"
    )
    set(python_target flroyale_cpython)
  else()
    find_package(Python3 3.12 COMPONENTS Development.Embed REQUIRED)
    set(python_target Python3::Python)
  endif()

  set(runtime_dir src/runtime/bridge)
  add_library(flroyale_python_bridge STATIC
    ${runtime_dir}/ios/FLPlatformRuntime.mm
    ${runtime_dir}/ios/flai_runtime_module.m
  )
  set_target_properties(flroyale_python_bridge PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED YES)
  target_compile_options(flroyale_python_bridge PRIVATE -fobjc-arc)
  target_include_directories(flroyale_python_bridge PUBLIC ${runtime_dir}/ios)
  target_link_libraries(flroyale_python_bridge PUBLIC ${python_target} "${FLROYALE_FOUNDATION_FRAMEWORK}")

  if(FLROYALE_ONNXRUNTIME_FRAMEWORK)
    if(NOT EXISTS "${FLROYALE_ONNXRUNTIME_FRAMEWORK}/Headers/onnxruntime_c_api.h" OR
       NOT EXISTS "${FLROYALE_ONNXRUNTIME_FRAMEWORK}/onnxruntime")
      message(FATAL_ERROR "Set FLROYALE_ONNXRUNTIME_FRAMEWORK to an onnxruntime.framework slice for this SDK.")
    endif()
    add_library(flroyale_onnxruntime UNKNOWN IMPORTED)
    set_target_properties(flroyale_onnxruntime PROPERTIES
      IMPORTED_LOCATION "${FLROYALE_ONNXRUNTIME_FRAMEWORK}/onnxruntime"
      INTERFACE_INCLUDE_DIRECTORIES "${FLROYALE_ONNXRUNTIME_FRAMEWORK}/Headers"
    )
    add_library(flroyale_ort_bridge STATIC
      ${runtime_dir}/flai_ios.c
      ${runtime_dir}/flort_bridge_c.m
    )
    target_compile_options(flroyale_ort_bridge PRIVATE $<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>)
    target_link_libraries(flroyale_ort_bridge PUBLIC
      ${python_target}
      flroyale_onnxruntime
      "${FLROYALE_FOUNDATION_FRAMEWORK}"
      c++
    )
    foreach(framework IN ITEMS CoreFoundation Network Security SystemConfiguration)
      find_library(FLROYALE_${framework}_FRAMEWORK ${framework} REQUIRED)
      target_link_libraries(flroyale_ort_bridge PUBLIC "${FLROYALE_${framework}_FRAMEWORK}")
    endforeach()
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
      target_link_libraries(flroyale_ort_bridge PUBLIC "${FLROYALE_UI_FRAMEWORK}")
    endif()
    target_link_options(flroyale_ort_bridge INTERFACE "LINKER:-weak_framework,CoreML")
  endif()
endif()

include(CTest)
if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  add_executable(flroyale_components_smoke tests/components_smoke.cpp)
  target_link_options(flroyale_components_smoke PRIVATE "LINKER:-all_load")
  target_link_libraries(flroyale_components_smoke PRIVATE flroyale_port flroyale_bionic_shim)
  add_test(NAME flroyale_components COMMAND flroyale_components_smoke)
endif()
