cmake_minimum_required(VERSION 3.20)

# libs/scrap — C++20 перевод libs/scrap из rustdesk/rustdesk@d1013487
# (захват экрана X11/DXGI/Quartz, кодирование/декодирование VP8/VP9 через libvpx,
# преобразование цветов BGRA/NV12/I420/RGB через libyuv с чистым C++-фоллбеком).

find_path(VPX_INCLUDE_DIR NAMES vpx/vpx_encoder.h)
find_library(VPX_LIBRARY NAMES vpx)
if(NOT VPX_INCLUDE_DIR OR NOT VPX_LIBRARY)
    message(FATAL_ERROR "libvpx dev files not found (need vpx/vpx_encoder.h + libvpx)")
endif()

find_path(YUV_INCLUDE_DIR NAMES libyuv.h)
find_library(YUV_LIBRARY NAMES yuv)

set(SCRAP_SOURCES
    src/codec.cpp
    src/convert.cpp
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_path(XCB_INCLUDE_DIR NAMES xcb/xcb.h)
    find_library(XCB_LIBRARY NAMES xcb)
    find_library(XCB_SHM_LIBRARY NAMES xcb-shm)
    find_library(XCB_RANDR_LIBRARY NAMES xcb-randr)
    if(NOT XCB_INCLUDE_DIR OR NOT XCB_LIBRARY OR NOT XCB_SHM_LIBRARY OR NOT XCB_RANDR_LIBRARY)
        message(FATAL_ERROR "libxcb dev files not found (need xcb, xcb-shm, xcb-randr)")
    endif()
    list(APPEND SCRAP_SOURCES src/x11.cpp)
elseif(WIN32)
    list(APPEND SCRAP_SOURCES src/dxgi.cpp)
elseif(APPLE)
    list(APPEND SCRAP_SOURCES src/quartz.cpp)
endif()

add_library(scrap STATIC ${SCRAP_SOURCES})
target_include_directories(scrap
    PUBLIC
        include
        ${VPX_INCLUDE_DIR}
)
target_link_libraries(scrap PUBLIC ${VPX_LIBRARY})

if(YUV_INCLUDE_DIR AND YUV_LIBRARY)
    target_compile_definitions(scrap PRIVATE SCRAP_HAVE_LIBYUV=1)
    target_include_directories(scrap PRIVATE ${YUV_INCLUDE_DIR})
    target_link_libraries(scrap PUBLIC ${YUV_LIBRARY})
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_include_directories(scrap PRIVATE ${XCB_INCLUDE_DIR})
    target_link_libraries(scrap PUBLIC ${XCB_LIBRARY} ${XCB_SHM_LIBRARY} ${XCB_RANDR_LIBRARY})
elseif(WIN32)
    target_link_libraries(scrap PUBLIC d3d11 dxgi gdi32 user32)
elseif(APPLE)
    target_link_libraries(scrap PUBLIC "-framework CoreGraphics" "-framework CoreFoundation" "-framework IOSurface")
endif()
