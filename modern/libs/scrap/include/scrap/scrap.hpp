// SPDX-License-Identifier: AGPL-3.0-only
// scrap.hpp — port of libs/scrap/src/common/{mod,codec,convert,x11,dxgi,quartz}.rs
// (step 17, part 14 of d1013487).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace scrap {

// Stride alignment for I420 rows (upstream STRIDE_ALIGN = 16).
inline constexpr size_t kStrideAlign = 16;

enum class VideoCodecId {
    VP8,
    VP9,
};

struct Config {
    unsigned int width = 0;
    unsigned int height = 0;
    int timebase[2] = {1, 1000};
    unsigned int bitrate = 0;
    VideoCodecId codec = VideoCodecId::VP9;
    uint32_t rc_min_quantizer = 0;
    uint32_t rc_max_quantizer = 0;
    int32_t speed = 0;
};

struct EncodeFrame {
    std::vector<uint8_t> data;
    bool key = false;
    int64_t pts = 0;
};

// Decoded I420 frame (copy of the Y/U/V planes, safe to move
// and survives subsequent Decoder::decode/flush calls).
class Image {
public:
    Image() = default;
    Image(size_t width, size_t height, int stride_y, int stride_u, int stride_v,
          const uint8_t* plane_y, const uint8_t* plane_u, const uint8_t* plane_v);

    bool is_null() const { return width_ == 0 || height_ == 0 || y_.empty(); }
    size_t width() const { return width_; }
    size_t height() const { return height_; }
    int stride(size_t iplane) const { return iplane < 3 ? stride_[iplane] : 0; }

    const std::vector<uint8_t>& plane_y() const { return y_; }
    const std::vector<uint8_t>& plane_u() const { return u_; }
    const std::vector<uint8_t>& plane_v() const { return v_; }

    // Convert I420 -> BGRA (rgba=true, 4 bytes/pixel) or RGB (rgba=false, 3 bytes/pixel).
    void rgb(size_t stride_align, bool rgba, std::vector<uint8_t>& dst) const;

private:
    size_t width_ = 0;
    size_t height_ = 0;
    int stride_[3] = {0, 0, 0};
    std::vector<uint8_t> y_;
    std::vector<uint8_t> u_;
    std::vector<uint8_t> v_;
};

class Encoder {
public:
    Encoder(const Config& config, uint32_t num_threads);
    ~Encoder();

    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;
    Encoder(Encoder&& other) noexcept;
    Encoder& operator=(Encoder&& other) noexcept;

    std::vector<EncodeFrame> encode(int64_t pts, const uint8_t* data, size_t len,
                                    size_t stride_align = kStrideAlign);
    std::vector<EncodeFrame> encode(int64_t pts, const std::vector<uint8_t>& data,
                                    size_t stride_align = kStrideAlign) {
        return encode(pts, data.data(), data.size(), stride_align);
    }
    std::vector<EncodeFrame> flush();

    size_t width() const { return width_; }
    size_t height() const { return height_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    size_t width_ = 0;
    size_t height_ = 0;
};

class Decoder {
public:
    Decoder(VideoCodecId codec, uint32_t num_threads);
    ~Decoder();

    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;
    Decoder(Decoder&& other) noexcept;
    Decoder& operator=(Decoder&& other) noexcept;

    std::vector<Image> decode(const uint8_t* data, size_t len);
    std::vector<Image> decode(const std::vector<uint8_t>& data) {
        return decode(data.data(), data.size());
    }
    std::vector<Image> flush();
    std::vector<uint8_t> decode2rgb(const uint8_t* data, size_t len, bool rgba);
    std::vector<uint8_t> decode2rgb(const std::vector<uint8_t>& data, bool rgba) {
        return decode2rgb(data.data(), data.size(), rgba);
    }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// --- Format conversion (common/convert.rs) -------------------------------------

struct VpxI420Layout {
    size_t w = 0;
    size_t h = 0;
    size_t stride_y = 0;
    size_t stride_uv = 0;
    size_t u_offset = 0;
    size_t v_offset = 0;
};

VpxI420Layout get_vpx_i420_stride(size_t width, size_t height, size_t stride_align);

void bgra_to_i420(size_t width, size_t height, const uint8_t* src, size_t src_len,
                  std::vector<uint8_t>& dst);
void bgra_to_i420(size_t width, size_t height, const std::vector<uint8_t>& src,
                  std::vector<uint8_t>& dst);

void i420_to_rgb(size_t width, size_t height, const uint8_t* src, std::vector<uint8_t>& dst);

void i420_to_argb(const uint8_t* src_y, int stride_y, const uint8_t* src_u, int stride_u,
                  const uint8_t* src_v, int stride_v, uint8_t* dst_argb, int dst_stride, int width,
                  int height);

void i420_to_raw(const uint8_t* src_y, int stride_y, const uint8_t* src_u, int stride_u,
                 const uint8_t* src_v, int stride_v, uint8_t* dst_raw, int dst_stride, int width,
                 int height);

void nv12_to_i420(const uint8_t* src_y, int stride_y, const uint8_t* src_uv, int stride_uv,
                  size_t width, size_t height, std::vector<uint8_t>& dst);

void argb_mirror(const uint8_t* src_argb, int src_stride, uint8_t* dst_argb, int dst_stride,
                 int width, int height);

void argb_rotate(const uint8_t* src_argb, int src_stride, uint8_t* dst_argb, int dst_stride,
                 int width, int height, int mode);

// --- Screen capture (Display / Capturer) ---------------------------------------

struct Rect {
    int16_t x = 0;
    int16_t y = 0;
    uint16_t w = 0;
    uint16_t h = 0;
};

// WouldBlock exception (io::ErrorKind::WouldBlock analog for DXGI/Quartz).
class WouldBlockError : public std::runtime_error {
public:
    WouldBlockError() : std::runtime_error("would block") {}
};

class Display {
public:
    struct Impl;

    Display();
    explicit Display(std::shared_ptr<Impl> impl);
    ~Display();
    Display(const Display&) = default;
    Display& operator=(const Display&) = default;
    Display(Display&&) noexcept = default;
    Display& operator=(Display&&) noexcept = default;

    // Returns the primary display or throws std::runtime_error("connection refused" / "not found").
    static Display primary();
    // Returns all active displays or throws std::runtime_error("connection refused").
    static std::vector<Display> all();

    size_t width() const;
    size_t height() const;
    std::pair<int64_t, int64_t> origin() const;
    bool is_online() const;
    bool is_primary() const;
    std::string name() const;

    const std::shared_ptr<Impl>& impl() const { return impl_; }

private:
    std::shared_ptr<Impl> impl_;
};

struct FrameView {
    const uint8_t* data = nullptr;
    size_t size = 0;

    bool empty() const { return data == nullptr || size == 0; }
};

class Capturer {
public:
    Capturer(Display display, bool use_yuv);
    ~Capturer();

    Capturer(const Capturer&) = delete;
    Capturer& operator=(const Capturer&) = delete;
    Capturer(Capturer&& other) noexcept;
    Capturer& operator=(Capturer&& other) noexcept;

    size_t width() const;
    size_t height() const;

    // Capture the next frame (I420 when use_yuv=true, otherwise BGRA).
    FrameView frame(uint32_t timeout_ms);

    // Windows DXGI/GDI compatibility (no-op on Linux/macOS).
    bool is_gdi() const;
    bool set_gdi();
    void cancel_gdi();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace scrap
