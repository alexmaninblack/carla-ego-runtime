cmake_minimum_required(VERSION 3.24)

project(
  carla_ego_runtime
  VERSION 0.9.2
  DESCRIPTION "Native runtime and telemetry gateway for a CARLA ego vehicle"
  LANGUAGES CXX
)

option(
  CARLA_EGO_WITH_CARLA
  "Build native CARLA connectivity using an installed LibCarla package"
  OFF
)
option(
  CARLA_EGO_WITH_VISS
  "Build the TLS WebSocket VISS 3.1 endpoint"
  OFF
)
set(
  CARLA_EGO_BOOST_INCLUDE_DIR
  ""
  CACHE PATH
  "Directory containing Boost headers; the installed LibCarla include tree is supported"
)

if(CARLA_EGO_WITH_CARLA)
  find_package(Carla CONFIG REQUIRED)
endif()

add_library(
  carla-ego-runtime-core STATIC
  src/chase_camera.cpp
  src/runtime_options.cpp
  src/simulator_control_channel.cpp
  src/gnss.cpp
  src/vehicle_state.cpp
  src/vss.cpp
)
target_compile_features(carla-ego-runtime-core PUBLIC cxx_std_20)
target_include_directories(
  carla-ego-runtime-core
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

add_executable(carla-ego-runtime src/main.cpp)
if(NOT CARLA_EGO_WITH_VISS)
  target_link_libraries(carla-ego-runtime PRIVATE carla-ego-runtime-core)
endif()

if(CARLA_EGO_WITH_CARLA)
  target_sources(carla-ego-runtime PRIVATE src/runtime_carla.cpp)
  target_link_libraries(carla-ego-runtime PRIVATE Carla::carla-client)
  target_compile_definitions(carla-ego-runtime PRIVATE CARLA_EGO_WITH_CARLA=1)
else()
  target_sources(carla-ego-runtime PRIVATE src/runtime_stub.cpp)
endif()

if(CARLA_EGO_WITH_VISS)
  find_package(OpenSSL 3.0 REQUIRED)
  find_package(Threads REQUIRED)
  if(NOT CARLA_EGO_BOOST_INCLUDE_DIR)
    if(DEFINED Carla_INCLUDE_DIR AND
       EXISTS "${Carla_INCLUDE_DIR}/boost/beast.hpp" AND
       EXISTS "${Carla_INCLUDE_DIR}/boost/json.hpp")
      set(CARLA_EGO_BOOST_INCLUDE_DIR "${Carla_INCLUDE_DIR}")
    else()
      find_path(
        CARLA_EGO_DISCOVERED_BOOST_INCLUDE_DIR
        NAMES boost/beast.hpp boost/json.hpp
      )
      set(
        CARLA_EGO_BOOST_INCLUDE_DIR
        "${CARLA_EGO_DISCOVERED_BOOST_INCLUDE_DIR}"
      )
    endif()
  endif()
  if(NOT CARLA_EGO_BOOST_INCLUDE_DIR)
    message(FATAL_ERROR "Boost.Beast and Boost.JSON headers were not found")
  endif()

  add_library(
    carla-ego-runtime-viss STATIC
    src/boost_json.cpp
    src/qm_advisory.cpp
    src/viss_access.cpp
    src/viss_assignment_control.cpp
    src/viss_protocol.cpp
    src/viss_server.cpp
    src/vision_camera.cpp
    src/vision_exchange.cpp
    src/vision_calibration.cpp
    src/vision_capture.cpp
  )
  target_compile_features(carla-ego-runtime-viss PUBLIC cxx_std_20)
  target_include_directories(
    carla-ego-runtime-viss
    PUBLIC
      "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
      "${CARLA_EGO_BOOST_INCLUDE_DIR}"
  )
  target_compile_definitions(
    carla-ego-runtime-viss
    PUBLIC
      BOOST_ERROR_CODE_HEADER_ONLY=1
      BOOST_SYSTEM_NO_LIB=1
  )
  target_link_libraries(
    carla-ego-runtime-viss
    PUBLIC
      carla-ego-runtime-core
      OpenSSL::SSL
      OpenSSL::Crypto
      Threads::Threads
  )
  target_link_libraries(carla-ego-runtime PRIVATE carla-ego-runtime-viss)
  target_compile_definitions(carla-ego-runtime PRIVATE CARLA_EGO_WITH_VISS=1)
  if(APPLE)
    target_sources(carla-ego-runtime-viss PRIVATE src/vision_jpeg_apple.cpp)
    target_link_libraries(carla-ego-runtime-viss PUBLIC "-framework CoreFoundation" "-framework CoreGraphics" "-framework ImageIO")
    target_compile_definitions(carla-ego-runtime-viss PUBLIC CARLA_EGO_VISION_JPEG_APPLE=1)
  endif()

  add_executable(carla-viss-client src/viss_client.cpp)
  target_compile_features(carla-viss-client PRIVATE cxx_std_20)
  target_include_directories(
    carla-viss-client PRIVATE "${CARLA_EGO_BOOST_INCLUDE_DIR}"
  )
  target_compile_definitions(
    carla-viss-client
    PRIVATE
      BOOST_ERROR_CODE_HEADER_ONLY=1
      BOOST_SYSTEM_NO_LIB=1
  )
  target_link_libraries(
    carla-viss-client
    PRIVATE
      carla-ego-runtime-viss
      OpenSSL::SSL
      OpenSSL::Crypto
      Threads::Threads
  )
endif()

function(carla_ego_enable_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive-)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endfunction()

carla_ego_enable_warnings(carla-ego-runtime-core)
carla_ego_enable_warnings(carla-ego-runtime)
if(CARLA_EGO_WITH_VISS)
  carla_ego_enable_warnings(carla-ego-runtime-viss)
  carla_ego_enable_warnings(carla-viss-client)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(runtime-options-test tests/runtime_options_test.cpp)
  target_link_libraries(runtime-options-test PRIVATE carla-ego-runtime-core)
  carla_ego_enable_warnings(runtime-options-test)

  add_executable(vehicle-state-test tests/vehicle_state_test.cpp)
  target_link_libraries(vehicle-state-test PRIVATE carla-ego-runtime-core)
  carla_ego_enable_warnings(vehicle-state-test)

  add_executable(vss-projection-test tests/vss_projection_test.cpp)
  target_link_libraries(vss-projection-test PRIVATE carla-ego-runtime-core)
  carla_ego_enable_warnings(vss-projection-test)

  add_executable(
    simulator-control-channel-test
    tests/simulator_control_channel_test.cpp
  )
  target_link_libraries(
    simulator-control-channel-test PRIVATE carla-ego-runtime-core
  )
  carla_ego_enable_warnings(simulator-control-channel-test)

  add_test(NAME runtime_options COMMAND runtime-options-test)
  add_test(NAME vehicle_state COMMAND vehicle-state-test)
  add_test(NAME vss_projection COMMAND vss-projection-test)
  add_test(NAME simulator_control_channel COMMAND simulator-control-channel-test)

  add_executable(gnss-test tests/gnss_test.cpp)
  target_link_libraries(gnss-test PRIVATE carla-ego-runtime-core)
  carla_ego_enable_warnings(gnss-test)
  add_test(NAME gnss COMMAND gnss-test)

  add_executable(chase-camera-test tests/chase_camera_test.cpp)
  target_link_libraries(chase-camera-test PRIVATE carla-ego-runtime-core)
  carla_ego_enable_warnings(chase-camera-test)
  add_test(NAME chase_camera COMMAND chase-camera-test)

  if(CARLA_EGO_WITH_VISS)
    add_executable(vision-calibration-test tests/vision_calibration_test.cpp)
    target_link_libraries(vision-calibration-test PRIVATE carla-ego-runtime-viss)
    target_include_directories(vision-calibration-test PRIVATE "${CARLA_EGO_BOOST_INCLUDE_DIR}")
    carla_ego_enable_warnings(vision-calibration-test)
    add_test(NAME vision_calibration COMMAND vision-calibration-test)
    add_executable(vision-exchange-test tests/vision_exchange_test.cpp)
    target_link_libraries(vision-exchange-test PRIVATE carla-ego-runtime-viss)
    target_include_directories(vision-exchange-test PRIVATE "${CARLA_EGO_BOOST_INCLUDE_DIR}")
    carla_ego_enable_warnings(vision-exchange-test)
    add_test(NAME vision_exchange COMMAND vision-exchange-test)
    set_tests_properties(vision_exchange PROPERTIES TIMEOUT 10)
    add_executable(vision-camera-test tests/vision_camera_test.cpp)
    target_link_libraries(vision-camera-test PRIVATE carla-ego-runtime-viss)
    target_include_directories(vision-camera-test PRIVATE "${CARLA_EGO_BOOST_INCLUDE_DIR}")
    carla_ego_enable_warnings(vision-camera-test)
    add_test(NAME vision_camera COMMAND vision-camera-test)
    set_tests_properties(vision_camera PROPERTIES TIMEOUT 15)
    add_executable(qm-advisory-test tests/qm_advisory_test.cpp)
    target_link_libraries(qm-advisory-test PRIVATE carla-ego-runtime-viss)
    target_include_directories(qm-advisory-test PRIVATE "${CARLA_EGO_BOOST_INCLUDE_DIR}")
    target_compile_options(qm-advisory-test PRIVATE -UNDEBUG)
    carla_ego_enable_warnings(qm-advisory-test)
    add_test(NAME qm_advisory COMMAND qm-advisory-test)

    add_executable(viss-dashboard-test tests/viss_dashboard_test.cpp)
    target_link_libraries(viss-dashboard-test PRIVATE carla-ego-runtime-viss)
    target_include_directories(viss-dashboard-test PRIVATE "${CARLA_EGO_BOOST_INCLUDE_DIR}")
    target_compile_options(viss-dashboard-test PRIVATE -UNDEBUG)
    carla_ego_enable_warnings(viss-dashboard-test)
    add_test(NAME viss_dashboard COMMAND viss-dashboard-test)

    add_executable(viss-protocol-test tests/viss_protocol_test.cpp)
    target_link_libraries(viss-protocol-test PRIVATE carla-ego-runtime-viss)
    target_include_directories(
      viss-protocol-test PRIVATE "${CARLA_EGO_BOOST_INCLUDE_DIR}"
    )
    carla_ego_enable_warnings(viss-protocol-test)
    add_test(NAME viss_protocol COMMAND viss-protocol-test)

    add_executable(viss-access-test tests/viss_access_test.cpp)
    target_link_libraries(viss-access-test PRIVATE carla-ego-runtime-viss)
    target_include_directories(
      viss-access-test PRIVATE "${CARLA_EGO_BOOST_INCLUDE_DIR}"
    )
    carla_ego_enable_warnings(viss-access-test)
    add_test(NAME viss_access COMMAND viss-access-test)

    add_executable(
      viss-assignment-control-test tests/viss_assignment_control_test.cpp
    )
    target_link_libraries(
      viss-assignment-control-test PRIVATE carla-ego-runtime-viss
    )
    target_include_directories(
      viss-assignment-control-test PRIVATE "${CARLA_EGO_BOOST_INCLUDE_DIR}"
    )
    carla_ego_enable_warnings(viss-assignment-control-test)
    add_test(
      NAME viss_assignment_control COMMAND viss-assignment-control-test
    )

    add_executable(viss-network-test tests/viss_network_test.cpp)
    target_link_libraries(
      viss-network-test
      PRIVATE
        carla-ego-runtime-viss
        OpenSSL::SSL
        OpenSSL::Crypto
        Threads::Threads
    )
    target_include_directories(
      viss-network-test PRIVATE "${CARLA_EGO_BOOST_INCLUDE_DIR}"
    )
    carla_ego_enable_warnings(viss-network-test)
    add_test(NAME viss_network COMMAND viss-network-test)
    set_tests_properties(viss_network PROPERTIES TIMEOUT 20)
  endif()
  add_test(
    NAME vss_overlay
    COMMAND
      "${CMAKE_COMMAND}"
      -DOVERLAY_FILE=${CMAKE_CURRENT_SOURCE_DIR}/vss/Vehicle.CarlaSimulation.vspec
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ValidateVssOverlay.cmake
  )
  add_test(NAME runtime_reports_version COMMAND carla-ego-runtime --version)
  add_test(NAME runtime_reports_help COMMAND carla-ego-runtime --help)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(
      NAME m5_tools
      COMMAND
        "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/m5_tools_test.py"
    )
    add_test(
      NAME external_control_protocol
      COMMAND
        "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/external_control_protocol_test.py"
    )
    add_test(
      NAME orchestrator_control
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/orchestrator_control_test.py"
    )
    add_test(NAME keyboard_bridge_recovery
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/keyboard_bridge_recovery_test.py")
    add_test(NAME m6_gateway_trust
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/m6_trust_test.py")
    add_test(
      NAME m6_tools
      COMMAND
        "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/m6_tools_test.py"
    )
    add_test(
      NAME m6_1_tools
      COMMAND
        "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/m6_1_tools_test.py"
    )
    add_test(
      NAME native_scene_mode
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_scene_mode_test.py"
    )
    add_test(
      NAME native_motion_status
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_motion_status_test.py"
    )
    add_test(
      NAME native_scene_caption
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_scene_caption_test.py"
    )
    add_test(
      NAME m6_2_handover
      COMMAND
        "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/m6_2_handover_test.py"
    )
    add_test(
      NAME brake_event_scenario
      COMMAND
        "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/brake_event_scenario_test.py"
    )
    add_test(
      NAME product_language
      COMMAND
        "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/product_language_test.py"
    )
    if(APPLE)
      add_test(
        NAME macos_launcher_installer
        COMMAND
          "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/macos_launcher_installer_test.py"
      )
      add_test(
        NAME keyboard_control_native
        COMMAND ${CMAKE_COMMAND} -E env
          CLANG_MODULE_CACHE_PATH=${CMAKE_BINARY_DIR}/swift-module-cache/clang
          SWIFT_MODULECACHE_PATH=${CMAKE_BINARY_DIR}/swift-module-cache/swift
          xcrun swiftc -typecheck
          "${CMAKE_CURRENT_SOURCE_DIR}/tools/KeyboardControl.swift"
          -framework AppKit
      )
    endif()
  endif()
  set_tests_properties(
    runtime_reports_version
    PROPERTIES PASS_REGULAR_EXPRESSION "carla-ego-runtime ${PROJECT_VERSION}"
  )
  set_tests_properties(
    runtime_reports_help
    PROPERTIES PASS_REGULAR_EXPRESSION "Usage: carla-ego-runtime"
  )
endif()

install(TARGETS carla-ego-runtime RUNTIME DESTINATION bin)
if(CARLA_EGO_WITH_VISS)
  install(TARGETS carla-viss-client RUNTIME DESTINATION bin)
endif()
