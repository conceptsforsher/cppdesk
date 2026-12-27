cmake_minimum_required(VERSION 3.20)

# libs/systray-rs — C++20 перевод libs/systray-rs из rustdesk/rustdesk@d1013487
# (системный трей: GTK3 на Linux, Shell_NotifyIconW на Windows, Cocoa на macOS).

set(SYSTRAY_SOURCES
    src/systray.cpp
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
    list(APPEND SYSTRAY_SOURCES src/linux.cpp)
elseif(WIN32)
    list(APPEND SYSTRAY_SOURCES src/win.cpp)
elseif(APPLE)
    list(APPEND SYSTRAY_SOURCES src/macos.cpp)
endif()

add_library(systray STATIC ${SYSTRAY_SOURCES})
target_include_directories(systray PUBLIC include)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(systray PUBLIC PkgConfig::GTK3)
elseif(WIN32)
    target_link_libraries(systray PUBLIC user32 shell32 gdi32)
endif()
