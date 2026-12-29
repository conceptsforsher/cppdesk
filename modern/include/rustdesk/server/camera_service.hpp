// SPDX-License-Identifier: AGPL-3.0-only
// camera_service.hpp — C++20 translation of modern src/server/camera_service.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Linux V4L2 webcam enumeration & frame capture (YUYV 4:2:2 / RGB24 -> I420),
// injectable test camera source for CI, and multi-subscriber VP9/AV1 ViewCamera
// streaming service.
#pragma once

#include <message.pb.h>
#include <scrap/modern_codecs.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::server {

struct RawYuvFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> i420;
};

using CameraFrameSinkFn = std::function<void(int32_t conn_id, const hbb::Message& msg)>;
using CameraFrameSourceFn = std::function<std::optional<RawYuvFrame>(uint32_t camera_idx)>;

// Converts packed YUYV (4:2:2, 2 bytes/pixel) to planar I420 (1.5 bytes/pixel).
void yuyv_to_i420(uint32_t width, uint32_t height, const uint8_t* yuyv, size_t yuyv_len,
                  std::vector<uint8_t>& out_i420);

// Converts packed RGB24 (3 bytes/pixel) to planar I420.
void rgb24_to_i420(uint32_t width, uint32_t height, const uint8_t* rgb, size_t rgb_len,
                   std::vector<uint8_t>& out_i420);

class CameraService {
public:
    explicit CameraService(CameraFrameSourceFn custom_source = nullptr);
    ~CameraService();

    CameraService(const CameraService&) = delete;
    CameraService& operator=(const CameraService&) = delete;

    // Enumerates live Linux V4L2 cameras (/dev/video*) plus synthetic camera if custom_source set.
    std::vector<scrap::CameraInfo> list_cameras() const;

    void add_subscriber(int32_t conn_id, uint32_t camera_idx, scrap::CodecFormat codec,
                        CameraFrameSinkFn sink);
    void remove_subscriber(int32_t conn_id);
    void switch_camera(int32_t conn_id, uint32_t camera_idx);
    size_t subscriber_count() const;

    // Captures & encodes one frame from each active camera to all subscribers.
    size_t pump_once();

    void start(uint32_t fps = 24);
    void stop();
    bool is_running() const;

    // Attempts a single live V4L2 frame grab from `device_path` (e.g. "/dev/video0").
    static std::optional<RawYuvFrame> grab_v4l2_frame(const std::string& device_path,
                                                      uint32_t req_w = 640, uint32_t req_h = 480);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rustdesk::server
