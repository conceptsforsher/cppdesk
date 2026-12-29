# SPDX-License-Identifier: AGPL-3.0-only
cmake_minimum_required(VERSION 3.20)
# Modern RustDesk version (Cargo.toml [package] version = "1.5.5" at 8cf2266).
project(cppdesk_modern VERSION 1.5.5 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

string(TIMESTAMP CPPDESK_MODERN_BUILD_DATE "%Y-%m-%d %H:%M")
configure_file(
    cmake/version.hpp.in
    "${CMAKE_CURRENT_BINARY_DIR}/generated/cppdesk_modern/version.hpp"
    @ONLY
)

# Protobuf: CONFIG target preferred so Abseil DSOs propagate for protobuf >= 22.
find_package(Protobuf CONFIG QUIET)
add_library(cppdesk_modern_protobuf INTERFACE)
if(TARGET protobuf::libprotobuf)
    target_link_libraries(cppdesk_modern_protobuf INTERFACE protobuf::libprotobuf)
else()
    find_path(PROTOBUF_INCLUDE_DIR NAMES google/protobuf/message.h)
    find_library(PROTOBUF_LIBRARY NAMES protobuf)
    if(NOT PROTOBUF_INCLUDE_DIR OR NOT PROTOBUF_LIBRARY)
        message(FATAL_ERROR "libprotobuf dev files not found (need message.h + libprotobuf)")
    endif()
    target_include_directories(cppdesk_modern_protobuf INTERFACE ${PROTOBUF_INCLUDE_DIR})
    target_link_libraries(cppdesk_modern_protobuf INTERFACE ${PROTOBUF_LIBRARY})
endif()

if(TARGET protobuf::protoc)
    set(PROTOC_CMD protobuf::protoc)
elseif(Protobuf_PROTOC_EXECUTABLE)
    set(PROTOC_CMD "${Protobuf_PROTOC_EXECUTABLE}")
else()
    find_program(PROTOC_CMD NAMES protoc)
endif()
if(NOT PROTOC_CMD)
    message(FATAL_ERROR "protoc not found (install protobuf-compiler)")
endif()

set(PB_PROTO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/protos")
set(PB_PROTOS "${PB_PROTO_DIR}/message.proto" "${PB_PROTO_DIR}/rendezvous.proto")
set(PB_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/protos_gen")
file(MAKE_DIRECTORY "${PB_GEN_DIR}")
set(PB_SRCS "${PB_GEN_DIR}/message.pb.cc" "${PB_GEN_DIR}/rendezvous.pb.cc")
add_custom_command(
    OUTPUT ${PB_SRCS}
    COMMAND ${PROTOC_CMD} --proto_path=${PB_PROTO_DIR} --cpp_out=${PB_GEN_DIR} ${PB_PROTOS}
    DEPENDS ${PB_PROTOS}
    COMMENT "Generating modern protobuf sources"
    VERBATIM)

# --- hbb_common_modern ------------------------------------------------------
add_library(hbb_common_modern STATIC
    libs/hbb_common/src/lib.cpp
    libs/hbb_common/src/bytes_codec.cpp
    libs/hbb_common/src/compress.cpp
    libs/hbb_common/src/mem.cpp
    libs/hbb_common/src/sh.cpp
    libs/hbb_common/src/toml.cpp
    libs/hbb_common/src/json.cpp
    libs/hbb_common/src/config.cpp
    libs/hbb_common/src/password_security.cpp
    libs/hbb_common/src/tls_verifier.cpp
    libs/hbb_common/src/fingerprint.cpp
    libs/hbb_common/src/udp.cpp
    libs/hbb_common/src/tcp.cpp
    libs/hbb_common/src/tls.cpp
    libs/hbb_common/src/socket_client.cpp
    libs/hbb_common/src/proxy.cpp
    libs/hbb_common/src/crypto.cpp
    libs/hbb_common/src/log_throttle.cpp
    libs/hbb_common/src/rx_probe.cpp
    libs/hbb_common/src/websocket.cpp
    libs/hbb_common/src/permanent_password.cpp
    libs/hbb_common/src/config_ext.cpp
    libs/hbb_common/src/webrtc.cpp
    libs/hbb_common/src/transport_ext.cpp
    ${PB_SRCS}
)
target_include_directories(hbb_common_modern
    PUBLIC include "${PB_GEN_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(hbb_common_modern PUBLIC cppdesk_modern_protobuf)

find_path(ZSTD_INCLUDE_DIR NAMES zstd.h)
find_library(ZSTD_LIBRARY NAMES zstd)
if(NOT ZSTD_INCLUDE_DIR OR NOT ZSTD_LIBRARY)
    message(FATAL_ERROR "libzstd dev files not found (need zstd.h + libzstd)")
endif()
target_include_directories(hbb_common_modern PRIVATE ${ZSTD_INCLUDE_DIR})
target_link_libraries(hbb_common_modern PRIVATE ${ZSTD_LIBRARY})

find_path(SODIUM_INCLUDE_DIR NAMES sodium.h)
find_library(SODIUM_LIBRARY NAMES sodium)
if(NOT SODIUM_INCLUDE_DIR OR NOT SODIUM_LIBRARY)
    message(FATAL_ERROR "libsodium dev files not found (need sodium.h + libsodium)")
endif()
target_include_directories(hbb_common_modern PRIVATE ${SODIUM_INCLUDE_DIR})
target_link_libraries(hbb_common_modern PRIVATE ${SODIUM_LIBRARY})

find_package(OpenSSL REQUIRED)
target_link_libraries(hbb_common_modern PUBLIC OpenSSL::SSL OpenSSL::Crypto)

# --- base_modern ------------------------------------------------------------
add_library(base_modern STATIC
    libs/base/src/keyboard.cpp
    libs/base/src/fs.cpp
    libs/base/src/fs_download.cpp
    libs/base/src/fs_jobs.cpp
    libs/base/src/platform_linux.cpp
    libs/base/src/wayland_probe.cpp
    libs/base/src/platform_windows.cpp
    libs/base/src/platform_macos.cpp
)
target_link_libraries(base_modern PUBLIC hbb_common_modern)

# --- Workspace libraries ----------------------------------------------------
find_package(PkgConfig REQUIRED)
pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    pkg_check_modules(DBUS REQUIRED IMPORTED_TARGET dbus-1)
endif()

add_subdirectory(libs/magnum-opus)
add_subdirectory(libs/pulsectl)
add_subdirectory(libs/parity-tokio-ipc)
add_subdirectory(libs/systray-rs)
add_subdirectory(libs/enigo)
add_subdirectory(libs/scrap)

add_library(virtual_display_modern STATIC
    libs/virtual_display/src/virtual_display.cpp
)
target_include_directories(virtual_display_modern PUBLIC include)
target_link_libraries(virtual_display_modern PUBLIC ${CMAKE_DL_LIBS})

add_library(portable_modern STATIC
    libs/portable/src/portable.cpp
)
target_include_directories(portable_modern PUBLIC include)
target_link_libraries(portable_modern PUBLIC hbb_common_modern OpenSSL::Crypto)

add_library(remote_printer_modern STATIC
    libs/remote_printer/src/remote_printer.cpp
)
target_include_directories(remote_printer_modern PUBLIC include)
target_link_libraries(remote_printer_modern PUBLIC hbb_common_modern)

add_library(clipboard_modern STATIC
    libs/clipboard/src/clipboard.cpp
)
target_include_directories(clipboard_modern PUBLIC include)
target_link_libraries(clipboard_modern PUBLIC base_modern OpenSSL::Crypto)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(X11 REQUIRED)
    target_link_libraries(clipboard_modern PUBLIC X11::X11)
endif()

find_package(CURL REQUIRED)
find_library(XXHASH_LIBRARY NAMES xxhash REQUIRED)
find_path(XXHASH_INCLUDE_DIR NAMES xxhash.h REQUIRED)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_library(PAM_LIBRARY NAMES pam REQUIRED)
    find_library(UTIL_LIBRARY NAMES util REQUIRED)
    find_library(XRANDR_LIBRARY NAMES Xrandr REQUIRED)
    find_library(XFIXES_LIBRARY NAMES Xfixes REQUIRED)
endif()

# --- rustdesk_lang_modern (54 locales) --------------------------------------
add_subdirectory(src/lang)

# --- rustdesk_core_modern ---------------------------------------------------
add_library(rustdesk_core_modern STATIC
    libs/rustdesk/src/common.cpp
    libs/rustdesk/src/custom_server.cpp
    src/auth_2fa.cpp
    src/update_hash.cpp
    src/update_metadata.cpp
    src/updater.cpp
    src/audio_resampler.cpp
    src/lan.cpp
    src/kcp_stream.cpp
    src/trusted_devices.cpp
    src/whiteboard.cpp
    src/hbbs_http.cpp
    src/hbbs_sync.cpp
    src/keyboard.cpp
    src/keyboard_shortcuts.cpp
    src/port_forward.cpp
    src/port_forward_mux.cpp
    src/privacy_mode.cpp
    src/privacy_mode_linux.cpp
    src/ipc.cpp
    src/ipc_auth.cpp
    src/mcp_stdio.cpp
    src/rendezvous_mediator.cpp
    src/virtual_display_manager.cpp
    src/server/video_qos.cpp
    src/server/static_refresh.cpp
    src/server/drm_ipc.cpp
    src/server/uinput_and_rdp_input.cpp
    src/server/portable_and_terminal_helper.cpp
    src/server/terminal_service.cpp
    src/server/login_failure_check.cpp
    src/server/services.cpp
    src/server/connection.cpp
    src/server/server.cpp
    src/server/wayland_service.cpp
    src/server/camera_service.cpp
    src/server/recording_service.cpp
    src/server/switch_sides_and_voice.cpp
    src/server/clipboard_file_service.cpp
    src/client/screenshot.cpp
    src/client/audio_playback.cpp
    src/client/client.cpp
    src/client/client_engines.cpp
    src/ui_interface.cpp
    src/ui_session_interface.cpp
    src/ui_cm_interface.cpp
    src/tray_and_account.cpp
    src/core_main.cpp
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(rustdesk_core_modern PRIVATE
        src/platform/linux.cpp
        src/platform/linux_desktop.cpp
    )
elseif(WIN32)
    target_sources(rustdesk_core_modern PRIVATE src/platform/windows.cpp)
elseif(APPLE)
    target_sources(rustdesk_core_modern PRIVATE src/platform/macos.cpp)
endif()
target_include_directories(rustdesk_core_modern PRIVATE ${XXHASH_INCLUDE_DIR})
target_link_libraries(rustdesk_core_modern
    PUBLIC base_modern rustdesk_lang_modern clipboard_modern
           magnum_opus pulsectl parity_tokio_ipc systray enigo scrap
           virtual_display_modern portable_modern remote_printer_modern
    PRIVATE CURL::libcurl PkgConfig::CAIRO ${SODIUM_LIBRARY} ${XXHASH_LIBRARY})
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    pkg_check_modules(DRM QUIET IMPORTED_TARGET libdrm)
    target_link_libraries(rustdesk_core_modern
        PRIVATE X11::X11 ${XRANDR_LIBRARY} ${XFIXES_LIBRARY} ${PAM_LIBRARY} ${UTIL_LIBRARY} PkgConfig::DBUS)
    if(DRM_FOUND)
        target_compile_definitions(rustdesk_core_modern PRIVATE CPPDESK_HAS_LIBDRM=1)
        target_link_libraries(rustdesk_core_modern PRIVATE PkgConfig::DRM)
    endif()
endif()

# --- Native GTK3 + Cairo Desktop UI (rustdesk_ui_gtk_modern) ----------------
pkg_check_modules(GTK3 QUIET IMPORTED_TARGET gtk+-3.0)
if(GTK3_FOUND)
    add_library(rustdesk_ui_gtk_modern STATIC
        ui/theme.cpp
        ui/dialogs.cpp
        ui/canvas_widget.cpp
        ui/remote_window.cpp
        ui/file_transfer_window.cpp
        ui/terminal_window.cpp
        ui/port_forward_window.cpp
        ui/settings_dialog.cpp
        ui/cm_window.cpp
        ui/main_window.cpp
        ui/tabbed_remote_window.cpp
        ui/management_dialogs.cpp
        ui/gtk_app.cpp
    )
    target_link_libraries(rustdesk_ui_gtk_modern
        PUBLIC rustdesk_core_modern PkgConfig::GTK3 PkgConfig::CAIRO)
endif()

# --- Main executable (cppdesk_modern) ---------------------------------------
add_executable(cppdesk_modern
    src/main.cpp
)
target_link_libraries(cppdesk_modern PRIVATE rustdesk_core_modern ${SODIUM_LIBRARY})
if(GTK3_FOUND)
    target_compile_definitions(cppdesk_modern PRIVATE CPPDESK_HAS_GTK3_UI=1)
    target_link_libraries(cppdesk_modern PRIVATE rustdesk_ui_gtk_modern)
endif()

# --- Tests ------------------------------------------------------------------
include(CTest)

function(cppdesk_modern_test name src)
    add_executable(${name} ${src})
    target_link_libraries(${name} PRIVATE ${ARGN})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

cppdesk_modern_test(test_hbb_common_modern tests/test_hbb_common.cpp hbb_common_modern)
cppdesk_modern_test(test_base_modern tests/test_base.cpp base_modern)
cppdesk_modern_test(test_config_modern tests/test_config.cpp hbb_common_modern)
cppdesk_modern_test(test_password_security_modern tests/test_password_security.cpp hbb_common_modern)
cppdesk_modern_test(test_tls_verifier_modern tests/test_tls_verifier.cpp hbb_common_modern)
cppdesk_modern_test(test_fingerprint_modern tests/test_fingerprint.cpp hbb_common_modern)
cppdesk_modern_test(test_udp_modern tests/test_udp_modern.cpp hbb_common_modern)
cppdesk_modern_test(test_tcp_modern tests/test_tcp_modern.cpp hbb_common_modern)
cppdesk_modern_test(test_tls_stream_modern tests/test_tls_stream.cpp hbb_common_modern)
cppdesk_modern_test(test_socket_client_modern tests/test_socket_client.cpp hbb_common_modern)
cppdesk_modern_test(test_proxy_modern tests/test_proxy.cpp hbb_common_modern)
cppdesk_modern_test(test_websocket_modern tests/test_websocket.cpp hbb_common_modern)
cppdesk_modern_test(test_fs_security_modern tests/test_fs_security.cpp base_modern)
cppdesk_modern_test(test_fs_listing_modern tests/test_fs_listing.cpp base_modern)
cppdesk_modern_test(test_transfer_job_modern tests/test_transfer_job.cpp base_modern)
cppdesk_modern_test(test_digest_policy_modern tests/test_digest_policy.cpp base_modern)
cppdesk_modern_test(test_base_download_modern tests/test_base_download.cpp base_modern)
cppdesk_modern_test(test_base_platform_modern tests/test_base_platform.cpp base_modern)
cppdesk_modern_test(test_lang_modern tests/test_lang.cpp rustdesk_lang_modern)
cppdesk_modern_test(test_common_modern tests/test_common_modern.cpp rustdesk_core_modern)
cppdesk_modern_test(test_custom_server_modern tests/test_custom_server.cpp rustdesk_core_modern)
cppdesk_modern_test(test_core_utils_modern tests/test_core_utils.cpp rustdesk_core_modern)
cppdesk_modern_test(test_updater_modern tests/test_updater.cpp rustdesk_core_modern ${SODIUM_LIBRARY})
cppdesk_modern_test(test_trusted_devices_modern tests/test_trusted_devices.cpp rustdesk_core_modern)
cppdesk_modern_test(test_whiteboard_http_modern tests/test_whiteboard_http.cpp rustdesk_core_modern)
cppdesk_modern_test(test_modern_libs tests/test_modern_libs.cpp rustdesk_core_modern)
cppdesk_modern_test(test_scrap_modern tests/test_scrap_modern.cpp scrap)
cppdesk_modern_test(test_aux_libs tests/test_aux_libs.cpp virtual_display_modern portable_modern remote_printer_modern)
cppdesk_modern_test(test_wave2b_hbb tests/test_wave2b_hbb.cpp hbb_common_modern ${SODIUM_LIBRARY})
cppdesk_modern_test(test_clipboard_modern tests/test_clipboard_modern.cpp clipboard_modern)
cppdesk_modern_test(test_wave3b_core tests/test_wave3b_core.cpp rustdesk_core_modern ${SODIUM_LIBRARY})
cppdesk_modern_test(test_wave4a_server tests/test_wave4a_server.cpp rustdesk_core_modern)
cppdesk_modern_test(test_client_server_e2e tests/test_client_server_e2e.cpp rustdesk_core_modern ${SODIUM_LIBRARY})
cppdesk_modern_test(test_wave5b_ui_cli tests/test_wave5b_ui_cli.cpp rustdesk_core_modern ${SODIUM_LIBRARY})
if(GTK3_FOUND)
    cppdesk_modern_test(test_ui_gtk3_modern tests/test_ui_gtk3_modern.cpp rustdesk_ui_gtk_modern ${SODIUM_LIBRARY})
    cppdesk_modern_test(test_wave8_integration tests/test_wave8_integration.cpp rustdesk_ui_gtk_modern ${SODIUM_LIBRARY})
    cppdesk_modern_test(test_ui_e2e_live tests/test_ui_e2e_live.cpp rustdesk_ui_gtk_modern ${SODIUM_LIBRARY})
endif()
cppdesk_modern_test(test_wave7_parity tests/test_wave7_parity.cpp rustdesk_core_modern ${SODIUM_LIBRARY})
cppdesk_modern_test(test_wave9_full_stack_e2e tests/test_wave9_full_stack_e2e.cpp rustdesk_core_modern ${SODIUM_LIBRARY})
cppdesk_modern_test(test_wave10_deep_parity tests/test_wave10_deep_parity.cpp rustdesk_core_modern)
cppdesk_modern_test(test_wave11_subsystems tests/test_wave11_subsystems.cpp rustdesk_core_modern ${SODIUM_LIBRARY})
