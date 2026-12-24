cmake_minimum_required(VERSION 3.16)
project(forkedjt_engine VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

set(ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/..")

find_package(Qt5 REQUIRED COMPONENTS Core Multimedia Network SerialPort)
find_package(Boost REQUIRED COMPONENTS log_setup log thread filesystem)
include(GenerateExportHeader)
find_package(PkgConfig REQUIRED)
pkg_check_modules(HAMLIB REQUIRED IMPORTED_TARGET hamlib)

# Minimal generated wsjtx_config.h for headless engine build
set(PROJECT_VERSION_MAJOR 0)
set(PROJECT_VERSION_MINOR 1)
set(PROJECT_VERSION_PATCH 0)
set(PROJECT_VERSION_TWEAK 0)
set(BUILD_TYPE_REVISION "forkedjt-phase1")
set(CMAKE_PROJECT_NAME "forkedjt")
set(PROJECT_NAME "forkedjt")
set(HAVE_HAMLIB_OLD_CACHING 0)
set(HAVE_HAMLIB_CACHING 1)
set(WSJT_RIG_NONE_CAN_SPLIT 0)
set(WSJT_SHARED_RUNTIME 0)
set(WSJT_SOFT_KEYING 0)
set(WSJT_ENABLE_EXPERIMENTAL_FEATURES 0)
set(WSJT_TRACE_UDP 0)
configure_file("${ROOT_DIR}/wsjtx_config.h.in" "${CMAKE_CURRENT_BINARY_DIR}/wsjtx_config.h" @ONLY)

add_library(forkedjt_engine STATIC
  EngineConfig.cpp
  EngineConfig.hpp
  RigController.cpp
  RigController.hpp
  "${ROOT_DIR}/Audio/AudioDevice.cpp"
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

target_include_directories(forkedjt_engine PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}"
  "${ROOT_DIR}"
)

generate_export_header(forkedjt_engine BASE_NAME udp EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/udp_export.h")

target_compile_definitions(forkedjt_engine PUBLIC
  BOOST_ALL_DYN_LINK
  UDP_STATIC_DEFINE
  QT5
)

target_compile_options(forkedjt_engine PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-include${CMAKE_CURRENT_BINARY_DIR}/wsjtx_config.h>
  $<$<COMPILE_LANGUAGE:C>:-include${CMAKE_CURRENT_BINARY_DIR}/wsjtx_config.h>
)

target_link_libraries(forkedjt_engine PUBLIC
  Qt5::Core
  Qt5::Multimedia
  Qt5::Network
  Qt5::SerialPort
  Boost::log_setup
  Boost::log
  Boost::thread
  Boost::filesystem
  PkgConfig::HAMLIB
)

add_executable(forkedjt-rig-probe
  forkedjt_rig_probe.cpp
)
target_link_libraries(forkedjt-rig-probe PRIVATE forkedjt_engine)
