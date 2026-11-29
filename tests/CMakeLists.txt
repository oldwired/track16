# Host tests of the player engine (no hardware, no UI): build and run inside the toolchain container with
# scripts/test-host.sh. Uses the build machine's own compiler, not the cross toolchain.
cmake_minimum_required(VERSION 3.25)
project(track16_tests LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
find_package(Threads REQUIRED)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/libopenmpt.cmake)

set(ROOT ${CMAKE_CURRENT_LIST_DIR}/..)
add_executable(player_test player_test.cpp LogStub.cpp ${ROOT}/app/Player.cpp ${ROOT}/app/Song.cpp ${ROOT}/app/Library.cpp ${ROOT}/app/Outs.cpp)
target_include_directories(player_test PRIVATE ${ROOT} ${ROOT}/hw)
target_link_libraries(player_test PRIVATE openmpt Threads::Threads)
target_compile_options(player_test PRIVATE -Wall -Wextra)

# Host tests of the hardware layer's device-independent parts (tests/hw_test.cpp): no modules, no devices. The
# audio_map parser lives in AlsaOutput.cpp and needs the build machine's ALSA headers (the preview image has them);
# without them that test is left out.
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/generated/ProjectIdentity.h CONTENT [[
#pragma once
namespace identity
{
inline constexpr const char* name = "track16";
inline constexpr const char* displayName = "Track16";
inline constexpr const char* id = "hw_test";
inline constexpr const char* version = "test";
inline constexpr const char* envPrefix = "TRACK16_HW_TEST";
}
]])
add_executable(hw_test hw_test.cpp ${ROOT}/hw/imx6/PanelCodec.cpp ${ROOT}/hw/imx6/StripCodec.cpp
               ${ROOT}/hw/imx6/AnalogBoard.cpp ${ROOT}/hw/controls/PadCurve.cpp ${ROOT}/hw/controls/ControlNames.cpp
               ${ROOT}/hw/controls/ControlSurface.cpp)
target_include_directories(hw_test PRIVATE ${ROOT}/hw ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(hw_test PRIVATE Threads::Threads)
target_compile_options(hw_test PRIVATE -Wall -Wextra)
find_package(ALSA)
if(ALSA_FOUND)
    target_sources(hw_test PRIVATE ${ROOT}/hw/common/AlsaOutput.cpp)
    target_compile_definitions(hw_test PRIVATE HW_TEST_ALSA=1)
    target_link_libraries(hw_test PRIVATE ALSA::ALSA)
endif()
