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

# Protobuf: same wiring as the 2021 tree (CONFIG target preferred; Abseil DSOs
# must be on the link line for protobuf >= 22).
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

add_library(hbb_common_modern STATIC
    libs/hbb_common/src/lib.cpp
    libs/hbb_common/src/bytes_codec.cpp
    libs/hbb_common/src/compress.cpp
    libs/hbb_common/src/mem.cpp
    libs/hbb_common/src/sh.cpp
    libs/hbb_common/src/toml.cpp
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
    libs/base/src/keyboard.cpp
    libs/base/src/fs.cpp
    libs/rustdesk/src/common.cpp
    libs/rustdesk/src/custom_server.cpp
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

include(CTest)
add_executable(test_hbb_common_modern tests/test_hbb_common.cpp)
target_link_libraries(test_hbb_common_modern PRIVATE hbb_common_modern)
add_test(NAME test_hbb_common_modern COMMAND test_hbb_common_modern)

add_executable(test_base_modern tests/test_base.cpp)
target_link_libraries(test_base_modern PRIVATE hbb_common_modern)
add_test(NAME test_base_modern COMMAND test_base_modern)

add_executable(test_config_modern tests/test_config.cpp)
target_link_libraries(test_config_modern PRIVATE hbb_common_modern)
add_test(NAME test_config_modern COMMAND test_config_modern)

add_executable(test_password_security_modern tests/test_password_security.cpp)
target_link_libraries(test_password_security_modern PRIVATE hbb_common_modern)
add_test(NAME test_password_security_modern COMMAND test_password_security_modern)

add_executable(test_tls_verifier_modern tests/test_tls_verifier.cpp)
target_link_libraries(test_tls_verifier_modern PRIVATE hbb_common_modern)
add_test(NAME test_tls_verifier_modern COMMAND test_tls_verifier_modern)

add_executable(test_fingerprint_modern tests/test_fingerprint.cpp)
target_link_libraries(test_fingerprint_modern PRIVATE hbb_common_modern)
add_test(NAME test_fingerprint_modern COMMAND test_fingerprint_modern)

add_executable(test_udp_modern tests/test_udp_modern.cpp)
target_link_libraries(test_udp_modern PRIVATE hbb_common_modern)
add_test(NAME test_udp_modern COMMAND test_udp_modern)

add_executable(test_tcp_modern tests/test_tcp_modern.cpp)
target_link_libraries(test_tcp_modern PRIVATE hbb_common_modern)
add_test(NAME test_tcp_modern COMMAND test_tcp_modern)

add_executable(test_tls_stream_modern tests/test_tls_stream.cpp)
target_link_libraries(test_tls_stream_modern PRIVATE hbb_common_modern)
add_test(NAME test_tls_stream_modern COMMAND test_tls_stream_modern)

add_executable(test_socket_client_modern tests/test_socket_client.cpp)
target_link_libraries(test_socket_client_modern PRIVATE hbb_common_modern)
add_test(NAME test_socket_client_modern COMMAND test_socket_client_modern)

add_executable(test_proxy_modern tests/test_proxy.cpp)
target_link_libraries(test_proxy_modern PRIVATE hbb_common_modern)
add_test(NAME test_proxy_modern COMMAND test_proxy_modern)

add_executable(test_fs_security_modern tests/test_fs_security.cpp)
target_link_libraries(test_fs_security_modern PRIVATE hbb_common_modern)
add_test(NAME test_fs_security_modern COMMAND test_fs_security_modern)

add_executable(test_fs_listing_modern tests/test_fs_listing.cpp)
target_link_libraries(test_fs_listing_modern PRIVATE hbb_common_modern)
add_test(NAME test_fs_listing_modern COMMAND test_fs_listing_modern)

add_executable(test_transfer_job_modern tests/test_transfer_job.cpp)
target_link_libraries(test_transfer_job_modern PRIVATE hbb_common_modern)
add_test(NAME test_transfer_job_modern COMMAND test_transfer_job_modern)

add_executable(test_digest_policy_modern tests/test_digest_policy.cpp)
target_link_libraries(test_digest_policy_modern PRIVATE hbb_common_modern)
add_test(NAME test_digest_policy_modern COMMAND test_digest_policy_modern)

add_executable(test_common_modern tests/test_common_modern.cpp)
target_link_libraries(test_common_modern PRIVATE hbb_common_modern)
add_test(NAME test_common_modern COMMAND test_common_modern)

add_executable(test_custom_server_modern tests/test_custom_server.cpp)
target_link_libraries(test_custom_server_modern PRIVATE hbb_common_modern)
add_test(NAME test_custom_server_modern COMMAND test_custom_server_modern)
