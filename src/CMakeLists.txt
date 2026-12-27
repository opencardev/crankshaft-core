# Project: Crankshaft
# This file is part of Crankshaft project.
# Copyright (C) 2025 OpenCarDev Team
#
#  Crankshaft is free software: you can redistribute it and/or modify
#  it under the terms of the GNU General Public License as published by
#  the Free Software Foundation; either version 3 of the License, or
#  (at your option) any later version.
#
#  Crankshaft is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU General Public License for more details.
#
#  You should have received a copy of the GNU General Public License
#  along with Crankshaft. If not, see <http://www.gnu.org/licenses/>.

cmake_minimum_required(VERSION 3.16)

project(crankshaft-core)

include(GNUInstallDirs)

option(BUILD_TESTS "Build core unit tests" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/cmake")
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/../cmake_modules")
include(CrankshaftAasdk)
include(DebPackageFilename)

include(FetchContent)

# Prevent vendored dependencies from installing into the runtime DEB.
set(INSTALL_GTEST OFF CACHE BOOL "Disable gtest install rules" FORCE)
set(JSON_Install OFF CACHE BOOL "Disable nlohmann_json install rules" FORCE)
set(JSON_BuildTests OFF CACHE BOOL "Disable nlohmann_json tests" FORCE)
set(JSON_SCHEMA_VALIDATOR_BUILD_TESTS OFF CACHE BOOL "Disable json-schema-validator tests" FORCE)
set(JSON_SCHEMA_VALIDATOR_INSTALL OFF CACHE BOOL "Disable json-schema-validator install rules" FORCE)

FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.14.0
)
FetchContent_MakeAvailable(googletest)

# JSON library (nlohmann) and JSON Schema validator (pboettch)
FetchContent_Declare(
  nlohmann_json
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG v3.11.2
)
FetchContent_Declare(
  nlohmann_json_schema_validator
  GIT_REPOSITORY https://github.com/pboettch/json-schema-validator.git
  # use the repository default branch to avoid tagging mismatch in CI images
  GIT_TAG main
)
FetchContent_MakeAvailable(nlohmann_json nlohmann_json_schema_validator)

find_package(Qt6 REQUIRED COMPONENTS Core Network WebSockets Gui DBus Bluetooth Sql)

# Find GStreamer for multimedia
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTREAMER REQUIRED gstreamer-1.0)
pkg_check_modules(GSTREAMER_APP REQUIRED gstreamer-app-1.0)
pkg_check_modules(GSTREAMER_VIDEO REQUIRED gstreamer-video-1.0)
pkg_check_modules(GSTREAMER_AUDIO REQUIRED gstreamer-audio-1.0)
pkg_check_modules(GSTREAMER_WEBRTC QUIET gstreamer-webrtc-1.0)
pkg_check_modules(GSTREAMER_SDP QUIET gstreamer-sdp-1.0)

# Find DBus for wireless/bluetooth
pkg_check_modules(DBUS REQUIRED dbus-1)

# Find libusb for Android Auto
pkg_check_modules(LIBUSB REQUIRED libusb-1.0)

# Find OpenSSL for AASDK
find_package(OpenSSL REQUIRED)

# Find AASDK (built externally by build.sh)
message(STATUS "Looking for AASDK system package")
if(NOT CRANKSHAFT_AASDK_FOUND)
  message(FATAL_ERROR "AASDK not found. Use --with-aasdk option in build.sh to build and install AASDK")
endif()

# When using installed AASDK, we need system protobuf
find_package(Protobuf REQUIRED)


# Core sources (excluding main.cpp)
set(CORE_SOURCES
  CoreApplicationRunner.cpp
  CoreApplicationRunner.h

  # Core Services
  services/eventbus/EventBus.cpp
  services/websocket/WebSocketServer.cpp
  services/config/ConfigService.cpp
  services/logging/Logger.cpp
  services/profile/ProfileManager.cpp
  services/service_manager/ServiceManager.cpp
  services/android_auto/AndroidAutoService.cpp
  services/android_auto/MockAndroidAutoService.cpp
  services/android_auto/RealAndroidAutoService.cpp
  services/android_auto/AasdkErrorClassification.h
  services/android_auto/WiFiManagerWirelessNetworkManager.cpp
  services/android_auto/ProtocolHelpers.cpp
  services/preferences/PreferencesService.cpp
  services/session/SessionStore.cpp
  services/audio/AudioRouter.cpp
  services/audio/AudioOutputs.cpp
  services/extensions/ExtensionManager.cpp
  services/diagnostics/DiagnosticsEndpoint.cpp
  services/obd/ObdService.cpp
  services/obd/ObdProfile.cpp

  # Transport Layer
  hal/transport/Transport.cpp
  hal/transport/UARTTransport.cpp
  hal/transport/TcpTransport.cpp

  # OBD Adapter Link (ELM327 text protocol over any transport)
  hal/obd/Elm327Framer.cpp
  hal/obd/Elm327Link.cpp
  hal/obd/ObdMode01.cpp
  hal/obd/ObdDtc.cpp
  hal/transport/BleTransport.cpp

  # Functional Device Layer
  hal/functional/FunctionalDevice.cpp
  hal/functional/GPSDevice.cpp
  hal/functional/CANDevice.cpp
  hal/functional/WiFiManagerImpl.cpp
  hal/functional/BluetoothManagerImpl.cpp

  # Mock Transports
  hal/mocks/transport/MockTransport.cpp

  # Multimedia HAL
  hal/multimedia/IVideoDecoder.cpp
  hal/multimedia/GStreamerWebRtcBridge.h
  hal/multimedia/GStreamerVideoDecoder.cpp
  hal/multimedia/GStreamerWebRtcBridge.cpp
  hal/multimedia/AudioHAL.cpp
  hal/multimedia/VideoHAL.cpp
  hal/multimedia/MediaPipeline.cpp

  # Wireless HAL
  hal/wireless/WiFiHAL.cpp
  hal/wireless/BluetoothHAL.cpp
  hal/wireless/BluetoothPairingAgent.cpp
  hal/wireless/BluetoothPairingPrompts.cpp
  hal/wireless/NetworkService.cpp
  hal/wireless/WiFiManager.cpp
  hal/wireless/BluetoothManager.cpp
)


# Library target for core logic
add_library(crankshaft-core-lib STATIC ${CORE_SOURCES})
# Ensure GStreamer include dirs are available to the core library
target_include_directories(crankshaft-core-lib PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${GSTREAMER_INCLUDE_DIRS}
  ${GSTREAMER_APP_INCLUDE_DIRS}
  ${GSTREAMER_VIDEO_INCLUDE_DIRS}
  ${GSTREAMER_AUDIO_INCLUDE_DIRS}
  ${GSTREAMER_WEBRTC_INCLUDE_DIRS}
  ${GSTREAMER_SDP_INCLUDE_DIRS}
  ${DBUS_INCLUDE_DIRS}
  ${LIBUSB_INCLUDE_DIRS}
)

# Executable target (main.cpp only)
add_executable(crankshaft-core main.cpp)
target_link_libraries(crankshaft-core PRIVATE crankshaft-core-lib)


# Option to enable/disable CRANKSHAFT_AASDK_OLD_API macro
option(CRANKSHAFT_AASDK_OLD_API "Enable old AASDK API compatibility" ON)

if(CRANKSHAFT_AASDK_OLD_API)
  target_compile_definitions(crankshaft-core-lib PRIVATE CRANKSHAFT_AASDK_OLD_API)
  target_compile_definitions(crankshaft-core PRIVATE CRANKSHAFT_AASDK_OLD_API)
  # Propagate to all core-related targets (UI, tests, etc.)
  foreach(target crankshaft-core crankshaft-ui crankshaft-ui-slim crankshaft-tests)
    if(TARGET ${target})
      target_compile_definitions(${target} PRIVATE CRANKSHAFT_AASDK_OLD_API)
    endif()
  endforeach()
endif()

target_include_directories(crankshaft-core PRIVATE 
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${GSTREAMER_INCLUDE_DIRS}
  ${GSTREAMER_APP_INCLUDE_DIRS}
  ${GSTREAMER_VIDEO_INCLUDE_DIRS}
  ${GSTREAMER_AUDIO_INCLUDE_DIRS}
  ${DBUS_INCLUDE_DIRS}
  ${LIBUSB_INCLUDE_DIRS}
)

# Prefer a vendored json-schema-validator include under external/
if(EXISTS ${CMAKE_SOURCE_DIR}/external/json-schema-validator/include)
  target_include_directories(crankshaft-core PRIVATE
    ${CMAKE_SOURCE_DIR}/external/json-schema-validator/include
  )
  target_compile_definitions(crankshaft-core PRIVATE CRANKSHAFT_JSON_SCHEMA_VALIDATOR=1)
elseif(DEFINED nlohmann_json_schema_validator_SOURCE_DIR)
  # If FetchContent populated the json-schema-validator sources, add its include dir
  target_include_directories(crankshaft-core PRIVATE
    ${nlohmann_json_schema_validator_SOURCE_DIR}/include
  )
  # Signal to the code that the json-schema-validator headers are available
  target_compile_definitions(crankshaft-core PRIVATE CRANKSHAFT_JSON_SCHEMA_VALIDATOR=1)
else()
  # Not available in this build environment (CI may block network). Use fallback
  target_compile_definitions(crankshaft-core PRIVATE CRANKSHAFT_JSON_SCHEMA_VALIDATOR=0)
endif()

# Expose repo source dir to C++ so runtime can locate the schema files during development.
target_compile_definitions(crankshaft-core-lib PRIVATE CRANKSHAFT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(crankshaft-core PRIVATE CRANKSHAFT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

set_target_properties(crankshaft-core-lib PROPERTIES
  AUTOMOC ON
)

set_target_properties(crankshaft-core PROPERTIES
  AUTOMOC ON
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/core
)

target_link_libraries(crankshaft-core-lib PUBLIC
  Qt6::Core
)

target_link_libraries(crankshaft-core-lib PRIVATE
  Qt6::Network
  Qt6::WebSockets
  Qt6::Gui
  Qt6::DBus
  Qt6::Bluetooth
  Qt6::Sql
  ${GSTREAMER_LIBRARIES}
  ${GSTREAMER_APP_LIBRARIES}
  ${GSTREAMER_VIDEO_LIBRARIES}
  ${GSTREAMER_AUDIO_LIBRARIES}
  ${GSTREAMER_WEBRTC_LIBRARIES}
  ${GSTREAMER_SDP_LIBRARIES}
  ${DBUS_LIBRARIES}
  ${LIBUSB_LIBRARIES}
  OpenSSL::SSL
  OpenSSL::Crypto
  protobuf::libprotobuf
  CRANKSHAFT_AASDK
  nlohmann_json::nlohmann_json
)

if(GSTREAMER_WEBRTC_FOUND AND GSTREAMER_SDP_FOUND)
  target_compile_definitions(crankshaft-core-lib PRIVATE HAVE_GSTREAMER_WEBRTC=1 GST_USE_UNSTABLE_API)
else()
  target_compile_definitions(crankshaft-core-lib PRIVATE HAVE_GSTREAMER_WEBRTC=0)
endif()
target_link_libraries(crankshaft-core PRIVATE crankshaft-core-lib)
  # Note: json-schema-validator is header-only and its include directories
  # are made available via FetchContent; no link target is required here.

# Install core executable
install(TARGETS crankshaft-core
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  COMPONENT core
)

# Install core configuration
install(FILES ${CMAKE_SOURCE_DIR}/config/crankshaft.json
  DESTINATION /etc/crankshaft
  COMPONENT core
)

# Add tests
if(BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# Install AA discovery trigger scripts
install(PROGRAMS
  ${CMAKE_SOURCE_DIR}/packaging/core/scripts/aa_discovery_trigger.sh
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/crankshaft
  COMPONENT core
)

# Install udev rules
install(FILES ${CMAKE_SOURCE_DIR}/packaging/core/udev/99-crankshaft.rules
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/udev/rules.d
  COMPONENT core
)

# Install systemd service unit
install(FILES ${CMAKE_SOURCE_DIR}/packaging/core/crankshaft-core.service
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/systemd/system
  COMPONENT core
)

# Debian packaging
find_package(Git QUIET)

set(CRANKSHAFT_CORE_VERSION_FALLBACK "0.1.0")
set(CRANKSHAFT_CORE_VERSION_AUTO "${CRANKSHAFT_CORE_VERSION_FALLBACK}")

if(GIT_FOUND)
  execute_process(
    COMMAND ${GIT_EXECUTABLE} -C ${CMAKE_SOURCE_DIR} rev-parse --short=8 HEAD
    OUTPUT_VARIABLE CRANKSHAFT_GIT_SHA
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
  execute_process(
    COMMAND ${GIT_EXECUTABLE} -C ${CMAKE_SOURCE_DIR} describe --tags --abbrev=0
    OUTPUT_VARIABLE CRANKSHAFT_GIT_TAG
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
  execute_process(
    COMMAND ${GIT_EXECUTABLE} -C ${CMAKE_SOURCE_DIR} show -s --format=%cd --date=format:%Y.%m.%d HEAD
    OUTPUT_VARIABLE CRANKSHAFT_GIT_DATE
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )

  if(CRANKSHAFT_GIT_SHA)
    if(CRANKSHAFT_GIT_TAG)
      string(REGEX REPLACE "^v" "" CRANKSHAFT_TAG_CLEAN "${CRANKSHAFT_GIT_TAG}")
      set(CRANKSHAFT_CORE_VERSION_AUTO "${CRANKSHAFT_TAG_CLEAN}+git.${CRANKSHAFT_GIT_SHA}")
    elseif(CRANKSHAFT_GIT_DATE)
      set(CRANKSHAFT_CORE_VERSION_AUTO "${CRANKSHAFT_GIT_DATE}+git.${CRANKSHAFT_GIT_SHA}")
    endif()
  endif()
endif()

set(CRANKSHAFT_CORE_VERSION_OVERRIDE "" CACHE STRING "Override Crankshaft core package version")
if(NOT CRANKSHAFT_CORE_VERSION_OVERRIDE AND DEFINED ENV{VERSION} AND NOT "$ENV{VERSION}" STREQUAL "")
  set(CRANKSHAFT_CORE_VERSION_OVERRIDE "$ENV{VERSION}")
endif()
if(CRANKSHAFT_CORE_VERSION_OVERRIDE)
  set(CRANKSHAFT_CORE_VERSION "${CRANKSHAFT_CORE_VERSION_OVERRIDE}")
else()
  set(CRANKSHAFT_CORE_VERSION "${CRANKSHAFT_CORE_VERSION_AUTO}")
endif()
set(CPACK_GENERATOR "DEB")
set(CPACK_PACKAGE_NAME "crankshaft-core")
set(CPACK_PACKAGE_VENDOR "OpenCarDev")
set(CPACK_PACKAGE_CONTACT "OpenCarDev Team")
set(CPACK_PACKAGE_VERSION "${CRANKSHAFT_CORE_VERSION}")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
# Keep explicit Qt/system runtime dependencies and allow both legacy and t64
# package names so dependencies resolve across Debian/Ubuntu releases.
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libaasdk | libaasdk-amd64, libqt6core6 | libqt6core6t64, libqt6network6 | libqt6network6t64, libqt6websockets6 | libqt6websockets6t64, libqt6gui6 | libqt6gui6t64, libqt6dbus6 | libqt6dbus6t64, libqt6sql6 | libqt6sql6t64, libqt6bluetooth6 | libqt6bluetooth6t64, gstreamer1.0-tools, gstreamer1.0-plugins-base, gstreamer1.0-plugins-good, gstreamer1.0-plugins-bad, gstreamer1.0-nice, gstreamer1.0-libav, libgstreamer1.0-0 | libgstreamer1.0-0t64, libgstreamer-plugins-base1.0-0 | libgstreamer-plugins-base1.0-0t64, libgstreamer-plugins-bad1.0-0 | libgstreamer-plugins-bad1.0-0t64, libnice10 | libnice10t64, libsrtp2-1 | libsrtp2-1t64, dbus, libusb-1.0-0, libssl3 | libssl3t64, libprotobuf32 | libprotobuf32t64, libasound2 | libasound2t64, libpulse0 | libpulse0t64")
set(CPACK_COMPONENTS_ALL core)

# Resolve Debian package architecture for filename generation
if(TARGET_ARCH STREQUAL "amd64")
  set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
elseif(TARGET_ARCH STREQUAL "arm64")
  set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "arm64")
elseif(TARGET_ARCH STREQUAL "armhf")
  set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "armhf")
elseif(TARGET_ARCH STREQUAL "i386")
  set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "i386")
else()
  execute_process(
    COMMAND dpkg --print-architecture
    OUTPUT_VARIABLE DETECTED_ARCH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
  if(DETECTED_ARCH)
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "${DETECTED_ARCH}")
  else()
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
  endif()
endif()

# Configure DEB package filename using the DebPackageFilename module
configure_deb_filename(
    PACKAGE_NAME "${CPACK_PACKAGE_NAME}"
    VERSION "${CRANKSHAFT_CORE_VERSION}"
    ARCHITECTURE "${CPACK_DEBIAN_PACKAGE_ARCHITECTURE}"
)

set(CPACK_MONOLITHIC_INSTALL ON)
include(CPack)
