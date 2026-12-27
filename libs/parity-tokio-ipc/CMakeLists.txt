# libs/parity-tokio-ipc/CMakeLists.txt — translation of libs/parity-tokio-ipc/Cargo.toml
# (rustdesk's vendored fork of parity-tokio-ipc 0.7.2, MIT/Apache-2.0).

if(WIN32)
    add_library(parity_tokio_ipc STATIC src/win.cpp)
    target_link_libraries(parity_tokio_ipc PUBLIC advapi32)
else()
    add_library(parity_tokio_ipc STATIC src/unix.cpp)
endif()
target_include_directories(parity_tokio_ipc PUBLIC include)
target_compile_features(parity_tokio_ipc PUBLIC cxx_std_20)
