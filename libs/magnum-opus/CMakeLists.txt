cmake_minimum_required(VERSION 3.20)

# libs/magnum-opus — C++20 port of libs/magnum-opus from rustdesk/rustdesk@d1013487
# built on top of the system libopus library.

find_path(OPUS_INCLUDE_DIR NAMES opus/opus.h)
find_library(OPUS_LIBRARY NAMES opus)
if(NOT OPUS_INCLUDE_DIR OR NOT OPUS_LIBRARY)
    message(FATAL_ERROR "libopus dev files not found (install libopus-dev)")
endif()

add_library(magnum_opus STATIC src/opus.cpp)
target_include_directories(magnum_opus PUBLIC include ${OPUS_INCLUDE_DIR})
target_link_libraries(magnum_opus PUBLIC ${OPUS_LIBRARY})
