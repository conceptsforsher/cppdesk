// SPDX-License-Identifier: AGPL-3.0-only
// modern_codecs.hpp — modern RustDesk 1.5.5 multi-codec (AV1/H264/H265/I444),
// WebM recording, DRM/KMS, Wayland Portal/PipeWire, and V4L2 camera capture extensions for libs/scrap.
#pragma once

#include <scrap/scrap.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace scrap {

enum class CodecFormat {
    VP8,
    VP9,
    AV1,
    H264,
    H265,
};

std::string codec_format_name(CodecFormat fmt);
std::optional<CodecFormat> parse_codec_format(const std::string& name);

enum class ChromaFormat {
    I420,
    I444,
};

// --- I444 color conversion (common/convert.rs parity) -----------------------

void bgra_to_i444(size_t width, size_t height, const uint8_t* src_bgra,
                  std::vector<uint8_t>& dst_i444);
void i444_to_bgra(size_t width, size_t height, const uint8_t* src_i444,
                  std::vector<uint8_t>& dst_bgra);

// --- AV1 Encoder / Decoder via libaom (common/aom.rs parity) ----------------

struct AomEncoderConfig {
    uint32_t width = 0;
    uint32_t height = 0;
    float quality = 0.5f;  // 0.0 .. 1.0
    std::optional<size_t> keyframe_interval;
    bool i444 = false;
    uint32_t threads = 4;
};

class AomEncoder {
public:
    explicit AomEncoder(const AomEncoderConfig& cfg);
    ~AomEncoder();
    AomEncoder(const AomEncoder&) = delete;
    AomEncoder& operator=(const AomEncoder&) = delete;
    AomEncoder(AomEncoder&&) noexcept;
    AomEncoder& operator=(AomEncoder&&) noexcept;

    std::vector<EncodeFrame> encode(int64_t pts_ms, const uint8_t* yuv_data, size_t len,
                                    bool force_keyframe = false);
    std::vector<EncodeFrame> flush();
    void set_quality(float quality);

    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    bool i444() const { return i444_; }

    static std::pair<uint32_t, uint32_t> calc_q_values(float quality);
    static uint32_t calc_bitrate_kbps(uint32_t width, uint32_t height, float quality);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool i444_ = false;
};

class AomDecoder {
public:
    explicit AomDecoder(uint32_t threads = 4);
    ~AomDecoder();
    AomDecoder(const AomDecoder&) = delete;
    AomDecoder& operator=(const AomDecoder&) = delete;
    AomDecoder(AomDecoder&&) noexcept;
    AomDecoder& operator=(AomDecoder&&) noexcept;

    std::vector<Image> decode(const uint8_t* data, size_t len);
    std::vector<Image> decode(const std::vector<uint8_t>& data) {
        return decode(data.data(), data.size());
    }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// --- H.264 / H.265 Codec via FFmpeg libavcodec (common/hwcodec.rs parity) ---

struct FfmpegCodecAvailability {
    bool h264_encode = false;
    bool h264_decode = false;
    bool h265_encode = false;
    bool h265_decode = false;
    std::string h264_encoder_name;
    std::string h265_encoder_name;
};

FfmpegCodecAvailability probe_ffmpeg_codecs();

class FfmpegEncoder {
public:
    FfmpegEncoder(CodecFormat fmt, uint32_t width, uint32_t height, uint32_t bitrate_kbps,
                  uint32_t fps = 30, uint32_t threads = 2);
    ~FfmpegEncoder();
    FfmpegEncoder(const FfmpegEncoder&) = delete;
    FfmpegEncoder& operator=(const FfmpegEncoder&) = delete;
    FfmpegEncoder(FfmpegEncoder&&) noexcept;
    FfmpegEncoder& operator=(FfmpegEncoder&&) noexcept;

    std::vector<EncodeFrame> encode_i420(int64_t pts, const uint8_t* i420_data, size_t len,
                                         bool force_keyframe = false);
    std::vector<EncodeFrame> flush();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class FfmpegDecoder {
public:
    explicit FfmpegDecoder(CodecFormat fmt, uint32_t threads = 2);
    ~FfmpegDecoder();
    FfmpegDecoder(const FfmpegDecoder&) = delete;
    FfmpegDecoder& operator=(const FfmpegDecoder&) = delete;
    FfmpegDecoder(FfmpegDecoder&&) noexcept;
    FfmpegDecoder& operator=(FfmpegDecoder&&) noexcept;

    std::vector<Image> decode(const uint8_t* data, size_t len);
    std::vector<Image> flush();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// --- WebM / EBML Session Recorder (common/record.rs parity) -----------------

std::string sanitize_filename_component(const std::string& value);

enum class RecordStateKind { NewFile, NewFrame, WriteTail, RemoveFile };

struct RecordState {
    RecordStateKind kind = RecordStateKind::NewFrame;
    std::string filepath;
};

struct RecorderContext {
    bool server = false;
    std::string id;
    std::string dir;
    size_t display_idx = 0;
    bool camera = false;
    std::function<void(const RecordState&)> on_state;
};

class WebmRecorder {
public:
    WebmRecorder(const std::filesystem::path& filepath,
                 uint32_t width,
                 uint32_t height,
                 CodecFormat codec,
                 std::function<void(const RecordState&)> on_state = nullptr);
    ~WebmRecorder();
    WebmRecorder(const WebmRecorder&) = delete;
    WebmRecorder& operator=(const WebmRecorder&) = delete;

    bool write_video_frame(const uint8_t* data, size_t len, uint64_t timestamp_ms, bool keyframe);
    void finalize();

    uint64_t frames_written() const { return frames_written_; }
    const std::filesystem::path& path() const { return path_; }

    static std::filesystem::path build_recording_path(const RecorderContext& ctx, CodecFormat fmt);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::filesystem::path path_;
    uint64_t frames_written_ = 0;
};

// --- Linux DRM/KMS, Wayland Portal/PipeWire & V4L2 Camera Capture -----------

struct DrmDisplayInfo {
    std::string card_path;
    uint32_t crtc_id = 0;
    uint32_t connector_id = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fb_id = 0;
    std::string name;
};

std::vector<DrmDisplayInfo> enumerate_drm_displays();

struct WaylandPortalStatus {
    bool dbus_available = false;
    bool screencast_portal_available = false;
    bool remote_desktop_portal_available = false;
    bool pipewire_linked = false;
    std::string pipewire_version;
};

WaylandPortalStatus probe_wayland_portal_and_pipewire();

struct CameraInfo {
    uint32_t index = 0;
    std::string device_path;
    std::string name;
    std::string driver;
    uint32_t width = 0;
    uint32_t height = 0;
};

std::vector<CameraInfo> enumerate_v4l2_cameras();

}  // namespace scrap
