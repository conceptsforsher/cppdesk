cmake_minimum_required(VERSION 3.20)

# libs/enigo — C++20 port of libs/enigo from rustdesk/rustdesk@d1013487
# (keyboard/mouse emulation: libxdo on Linux, SendInput on Windows, CoreGraphics on macOS,
# plus the DSL parser).

set(ENIGO_SOURCES
    src/dsl.cpp
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_library(XDO_LIBRARY NAMES xdo)
    if(NOT XDO_LIBRARY)
        message(FATAL_ERROR "libxdo not found (install libxdo-dev)")
    endif()
    list(APPEND ENIGO_SOURCES src/linux.cpp src/uinput_linux.cpp)
elseif(WIN32)
    list(APPEND ENIGO_SOURCES src/win.cpp)
elseif(APPLE)
    list(APPEND ENIGO_SOURCES src/macos.cpp)
endif()

add_library(enigo STATIC ${ENIGO_SOURCES})
target_include_directories(enigo PUBLIC include)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(enigo PUBLIC ${XDO_LIBRARY})
elseif(WIN32)
    target_link_libraries(enigo PUBLIC user32)
elseif(APPLE)
    target_link_libraries(enigo PUBLIC "-framework ApplicationServices")
endif()
