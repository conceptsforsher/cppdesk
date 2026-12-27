# Frozen snapshot of step 22 (part 19 of upstream d1013487). Identical to the
# root build at step 22 except for the project name.
cmake_minimum_required(VERSION 3.20)
# Version parity: Cargo.toml [package] version = "1.1.2".
project(cppdesk_22_d1013487_source_code_part19 VERSION 1.1.2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# build.rs gen_version() parity: version string available to code as a header.
configure_file(
    cmake/version.hpp.in
    "${CMAKE_CURRENT_BINARY_DIR}/generated/cppdesk/version.hpp"
    @ONLY
)

# Protobuf: prefer the package config. protobuf >= 22 links Abseil, whose
# transitive DSOs must appear on the link line — a raw find_library() link
# fails with "DSO missing from command line" (absl::log_internal_check_op).
# The interface target below is inherited by libs/hbb_common.
find_package(Protobuf CONFIG QUIET)
add_library(cppdesk_protobuf INTERFACE)
if(TARGET protobuf::libprotobuf)
    target_link_libraries(cppdesk_protobuf INTERFACE protobuf::libprotobuf)
else()
    find_path(PROTOBUF_INCLUDE_DIR NAMES google/protobuf/message.h)
    find_library(PROTOBUF_LIBRARY NAMES protobuf)
    if(NOT PROTOBUF_INCLUDE_DIR OR NOT PROTOBUF_LIBRARY)
        message(FATAL_ERROR "libprotobuf dev files not found (need message.h + libprotobuf)")
    endif()
    target_include_directories(cppdesk_protobuf INTERFACE ${PROTOBUF_INCLUDE_DIR})
    target_link_libraries(cppdesk_protobuf INTERFACE ${PROTOBUF_LIBRARY})
endif()

# Workspace parity: Cargo.toml [workspace] members scrap/hbb_common/enigo/magnum-opus/pulsectl/systray.
add_subdirectory(libs/hbb_common)
add_subdirectory(libs/scrap)
add_subdirectory(libs/enigo)
add_subdirectory(libs/magnum-opus)
add_subdirectory(libs/pulsectl)
add_subdirectory(libs/systray-rs)
# Path dependency of the app crate (Cargo.toml: parity-tokio-ipc = { path =
# "libs/parity-tokio-ipc" }), the transport under src/ipc.rs. Step 14.
add_subdirectory(libs/parity-tokio-ipc)

# OpenSSL libcrypto (sha2 crate parity for the login handshake hashes).
# System package, offline-safe lookup like zstd/protobuf.
find_path(OPENSSL_INCLUDE_DIR NAMES openssl/sha.h)
find_library(CRYPTO_LIBRARY NAMES crypto)
if(NOT OPENSSL_INCLUDE_DIR OR NOT CRYPTO_LIBRARY)
    message(FATAL_ERROR "libcrypto dev files not found (need openssl/sha.h + libcrypto)")
endif()

# App crate parity: Cargo.toml builds the crate as a library ([lib], module
# map in src/lib.rs) plus the src/main.rs binary. Same split here: the
# rustdesk static library holds every app module, cppdesk links it, and the
# tests link it instead of recompiling app sources one by one (step 15).
add_library(rustdesk STATIC
    src/common.cpp
    src/rendezvous_mediator.cpp
    src/client.cpp
    src/key_map.cpp
    src/connection.cpp
    src/server.cpp
    src/audio_service.cpp
    src/video_service.cpp
    src/clipboard.cpp
    src/clipboard_service.cpp
    src/input_service.cpp
    src/ipc.cpp
    src/port_forward.cpp
    src/cli.cpp
    src/ui/ui.cpp
    src/ui/cm.cpp
    src/ui/remote.cpp
    src/ui/gtk_ui.cpp
    # std::process / whoami stand-ins (process.hpp, whoami.hpp)
    src/process.cpp
    src/whoami.cpp
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # platform/mod.rs: `pub use linux::*`. macOS/Windows arrive with the
    # platform step; until then other hosts fail to link (platform.hpp).
    target_sources(rustdesk PRIVATE src/platform/linux.cpp)
    find_library(X11_LIBRARY NAMES X11)
    find_library(XFIXES_LIBRARY NAMES Xfixes)
    if(NOT X11_LIBRARY OR NOT XFIXES_LIBRARY)
        message(FATAL_ERROR "libX11 / libXfixes not found (install libx11-dev libxfixes-dev)")
    endif()
    target_link_libraries(rustdesk PUBLIC ${X11_LIBRARY} ${XFIXES_LIBRARY})
endif()
if(WIN32)
    # build.rs build_windows() parity: compile src/windows.cc + src/platform/windows.cpp.
    target_sources(rustdesk PRIVATE src/platform/windows.cc src/platform/windows.cpp)
    target_link_libraries(rustdesk PUBLIC wtsapi32 advapi32 shell32 user32 gdi32)
elseif(APPLE)
    target_sources(rustdesk PRIVATE src/platform/macos.cpp src/ui/macos.cpp)
    target_link_libraries(rustdesk PUBLIC "-framework ApplicationServices" "-framework CoreFoundation")
endif()
target_include_directories(
    rustdesk
    PUBLIC
        "${CMAKE_CURRENT_BINARY_DIR}/generated"
        include
        # generated protobuf headers come from hbb_common's PUBLIC include
        # (build-time protos_gen, or the checked-in protos/gen fallback)
        ${OPENSSL_INCLUDE_DIR}
)
target_link_libraries(rustdesk PUBLIC hbb_common scrap enigo magnum_opus pulsectl systray parity_tokio_ipc cppdesk_protobuf ${CRYPTO_LIBRARY})
# NOTE: cppdesk_protobuf is defined above and shared with libs/hbb_common;
# the app calls libprotobuf directly.

add_executable(cppdesk src/main.cpp)
target_link_libraries(cppdesk PRIVATE rustdesk)

include(CTest)
add_subdirectory(tests)
