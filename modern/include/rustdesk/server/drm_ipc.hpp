// SPDX-License-Identifier: AGPL-3.0-only
// drm_ipc.hpp — C++20 translation of modern src/server/drm_capturer.rs and
// src/ipc/drm.rs (rustdesk@8cf2266, v1.5.5).
//
// Linux DRM/KMS connector/CRTC discovery via libdrm + authenticated AF_UNIX
// DRM capture IPC protocol (SO_PEERCRED verified) with shared-memory (memfd)
// frame exchange.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::server {

struct DrmConnectorDisplay {
    std::string card_path;
    uint32_t connector_id = 0;
    uint32_t crtc_id = 0;
    uint32_t fb_id = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t refresh_hz = 60;
    std::string name;
};

struct DrmFrameMeta {
    uint32_t display_index = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t fourcc = 0x34325241u;  // AR24 (BGRA8888)
    uint64_t sequence = 0;
    uint32_t byte_len = 0;
};

struct DrmCapturedFrame {
    DrmFrameMeta meta;
    std::vector<uint8_t> pixels;
};

// Enumerates active Linux DRM/KMS connectors & CRTCs across /dev/dri/card*.
// Returns an empty list gracefully on headless systems without DRM devices.
std::vector<DrmConnectorDisplay> probe_drm_displays();

// Framed DRM capture IPC server listening on an AF_UNIX socket, authenticating
// connecting peers via SO_PEERCRED (`ipc::auth::verify_unix_ipc_peer`) and
// delivering captured BGRA frames via shared memory (SCM_RIGHTS memfd or inline).
class DrmIpcServer {
public:
    using FrameProviderFn = std::function<std::optional<DrmCapturedFrame>(uint32_t display_idx)>;

    DrmIpcServer();
    ~DrmIpcServer();

    DrmIpcServer(const DrmIpcServer&) = delete;
    DrmIpcServer& operator=(const DrmIpcServer&) = delete;

    bool start(const std::filesystem::path& socket_path, FrameProviderFn provider,
               bool require_same_exe = false);
    void stop();
    bool is_running() const;
    uint64_t frames_served() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Client side of the DRM capture IPC protocol.
class DrmIpcClient {
public:
    DrmIpcClient() = default;
    ~DrmIpcClient();

    bool connect(const std::filesystem::path& socket_path);
    void disconnect();
    bool is_connected() const { return fd_ >= 0; }

    // Requests one frame for `display_idx` and receives pixels (mapping passed memfd if present).
    std::optional<DrmCapturedFrame> request_frame(uint32_t display_idx);

private:
    int fd_ = -1;
};

}  // namespace rustdesk::server
