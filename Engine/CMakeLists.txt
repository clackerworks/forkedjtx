cmake_minimum_required(VERSION 3.16)
project(forkedjtx_engine VERSION 0.4.0 LANGUAGES C CXX)

if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "forkedjtx targets Linux only (detected: ${CMAKE_SYSTEM_NAME})")
endif ()

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

set(ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/..")

include(GenerateExportHeader)
find_package(Qt5 REQUIRED COMPONENTS Core Multimedia Network SerialPort WebSockets)
find_package(Boost REQUIRED COMPONENTS log_setup log thread filesystem)
find_package(PkgConfig REQUIRED)
pkg_check_modules(HAMLIB REQUIRED IMPORTED_TARGET hamlib)
pkg_check_modules(FFTW3F REQUIRED IMPORTED_TARGET fftw3f)

set(PROJECT_VERSION_MAJOR 0)
set(PROJECT_VERSION_MINOR 3)
set(PROJECT_VERSION_PATCH 0)
set(PROJECT_VERSION_TWEAK 0)
set(BUILD_TYPE_REVISION "forkedjtx-phase3")
set(CMAKE_PROJECT_NAME "forkedjtx")
set(PROJECT_NAME "forkedjtx")
set(HAVE_HAMLIB_OLD_CACHING 0)
set(HAVE_HAMLIB_CACHING 1)
set(WSJT_RIG_NONE_CAN_SPLIT 0)
set(WSJT_SHARED_RUNTIME 0)
set(WSJT_SOFT_KEYING 0)
set(WSJT_ENABLE_EXPERIMENTAL_FEATURES 0)
set(WSJT_TRACE_UDP 0)
configure_file("${ROOT_DIR}/wsjtx_config.h.in" "${CMAKE_CURRENT_BINARY_DIR}/wsjtx_config.h" @ONLY)

add_library(forkedjtx_engine STATIC
  EngineConfig.cpp
  EngineConfig.hpp
  RigController.cpp
  RigController.hpp
  ToneGenerator.hpp
  ForkedJTXEngine.cpp
  ForkedJTXEngine.hpp
  fil4_compat.c
  "${ROOT_DIR}/Audio/AudioDevice.cpp"
  "${ROOT_DIR}/Audio/soundin.cpp"
  "${ROOT_DIR}/Audio/soundout.cpp"
  "${ROOT_DIR}/Detector/Detector.cpp"
  "${ROOT_DIR}/Decoder/decodedtext.cpp"
  "${ROOT_DIR}/Radio.cpp"
  "${ROOT_DIR}/RadioMetaType.cpp"
  "${ROOT_DIR}/Logger.cpp"
  "${ROOT_DIR}/Network/NetworkServerLookup.cpp"
  "${ROOT_DIR}/Transceiver/Transceiver.cpp"
  "${ROOT_DIR}/Transceiver/TransceiverBase.cpp"
  "${ROOT_DIR}/Transceiver/PollingTransceiver.cpp"
  "${ROOT_DIR}/Transceiver/EmulateSplitTransceiver.cpp"
  "${ROOT_DIR}/Transceiver/TransceiverFactory.cpp"
  "${ROOT_DIR}/Transceiver/HamlibTransceiver.cpp"
  "${ROOT_DIR}/Transceiver/hamlib_state_compat.c"
  "${ROOT_DIR}/Transceiver/HRDTransceiver.cpp"
  "${ROOT_DIR}/Transceiver/DXLabSuiteCommanderTransceiver.cpp"
)

generate_export_header(forkedjtx_engine BASE_NAME udp EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/udp_export.h")

target_include_directories(forkedjtx_engine PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}"
  "${ROOT_DIR}"
)

target_compile_definitions(forkedjtx_engine PUBLIC
  BOOST_ALL_DYN_LINK
  UDP_STATIC_DEFINE
  QT5
)

target_compile_options(forkedjtx_engine PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-include${CMAKE_CURRENT_BINARY_DIR}/wsjtx_config.h>
  $<$<COMPILE_LANGUAGE:C>:-include${CMAKE_CURRENT_BINARY_DIR}/wsjtx_config.h>
)

target_link_libraries(forkedjtx_engine PUBLIC
  Qt5::Core
  Qt5::Multimedia
  Qt5::Network
  Qt5::SerialPort
  Boost::log_setup
  Boost::log
  Boost::thread
  Boost::filesystem
  PkgConfig::HAMLIB
  PkgConfig::FFTW3F
)

add_executable(forkedjtx-rig-probe
  forkedjtx_rig_probe.cpp
)
target_link_libraries(forkedjtx-rig-probe PRIVATE forkedjtx_engine)

add_executable(forkedjtx-rx
  forkedjtx_rx.cpp
)
target_link_libraries(forkedjtx-rx PRIVATE forkedjtx_engine)

add_executable(forkedjtxd
  DaemonServer.cpp
  DaemonServer.hpp
  forkedjtxd.cpp
)
target_link_libraries(forkedjtxd PRIVATE
  forkedjtx_engine
  Qt5::WebSockets
)
