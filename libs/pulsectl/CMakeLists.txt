cmake_minimum_required(VERSION 3.20)

# libs/pulsectl — C++20 port of libs/pulsectl from rustdesk/rustdesk@d1013487
# built on top of system libraries libpulse and libpulse-simple (on Linux).

add_library(pulsectl STATIC src/pulsectl.cpp)
target_include_directories(pulsectl PUBLIC include)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_path(PULSE_INCLUDE_DIR NAMES pulse/pulseaudio.h)
    find_library(PULSE_LIBRARY NAMES pulse)
    find_library(PULSE_SIMPLE_LIBRARY NAMES pulse-simple)
    if(NOT PULSE_INCLUDE_DIR OR NOT PULSE_LIBRARY OR NOT PULSE_SIMPLE_LIBRARY)
        message(FATAL_ERROR "libpulse dev files not found (install libpulse-dev)")
    endif()
    target_include_directories(pulsectl PUBLIC ${PULSE_INCLUDE_DIR})
    target_link_libraries(pulsectl PUBLIC ${PULSE_LIBRARY} ${PULSE_SIMPLE_LIBRARY})
endif()
