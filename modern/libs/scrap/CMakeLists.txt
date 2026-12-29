# SPDX-License-Identifier: AGPL-3.0-only
cmake_minimum_required(VERSION 3.20)

find_package(PkgConfig REQUIRED)

find_path(VPX_INCLUDE_DIR NAMES vpx/vpx_encoder.h)
find_library(VPX_LIBRARY NAMES vpx)
if(NOT VPX_INCLUDE_DIR OR NOT VPX_LIBRARY)
    message(FATAL_ERROR "libvpx dev files not found")
endif()

find_path(YUV_INCLUDE_DIR NAMES libyuv.h)
find_library(YUV_LIBRARY NAMES yuv)

pkg_check_modules(AOM REQUIRED IMPORTED_TARGET aom)
pkg_check_modules(AVCODEC REQUIRED IMPORTED_TARGET libavcodec libavutil libswscale)

set(SCRAP_SOURCES
    src/codec.cpp
    src/convert.cpp
    src/aom_codec.cpp
    src/ffmpeg_codec.cpp
    src/record.cpp
    src/capture_linux_modern.cpp
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_path(XCB_INCLUDE_DIR NAMES xcb/xcb.h)
    find_library(XCB_LIBRARY NAMES xcb)
    find_library(XCB_SHM_LIBRARY NAMES xcb-shm)
    find_library(XCB_RANDR_LIBRARY NAMES xcb-randr)
    pkg_check_modules(DRM REQUIRED IMPORTED_TARGET libdrm)
    pkg_check_modules(DBUS REQUIRED IMPORTED_TARGET dbus-1)
    pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
    list(APPEND SCRAP_SOURCES src/x11.cpp)
elseif(WIN32)
    list(APPEND SCRAP_SOURCES src/dxgi.cpp)
elseif(APPLE)
    list(APPEND SCRAP_SOURCES src/quartz.cpp)
endif()

add_library(scrap STATIC ${SCRAP_SOURCES})
target_include_directories(scrap PUBLIC include ${VPX_INCLUDE_DIR})
target_link_libraries(scrap PUBLIC ${VPX_LIBRARY} PkgConfig::AOM PkgConfig::AVCODEC)

if(YUV_INCLUDE_DIR AND YUV_LIBRARY)
    target_compile_definitions(scrap PRIVATE SCRAP_HAVE_LIBYUV=1)
    target_include_directories(scrap PRIVATE ${YUV_INCLUDE_DIR})
    target_link_libraries(scrap PUBLIC ${YUV_LIBRARY})
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_include_directories(scrap PRIVATE ${XCB_INCLUDE_DIR})
    target_link_libraries(scrap PUBLIC ${XCB_LIBRARY} ${XCB_SHM_LIBRARY} ${XCB_RANDR_LIBRARY}
                          PkgConfig::DRM PkgConfig::DBUS PkgConfig::PIPEWIRE)
elseif(WIN32)
    target_link_libraries(scrap PUBLIC d3d11 dxgi gdi32 user32)
elseif(APPLE)
    target_link_libraries(scrap PUBLIC "-framework CoreGraphics" "-framework CoreFoundation" "-framework IOSurface")
endif()
