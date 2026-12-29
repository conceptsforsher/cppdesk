// SPDX-License-Identifier: AGPL-3.0-only
// codec.cpp — port of libs/scrap/src/common/codec.rs (libvpx VP8/VP9).
#include <scrap/scrap.hpp>

#include <vpx/vp8cx.h>
#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>
#include <vpx/vpx_encoder.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

namespace scrap {
namespace {

unsigned int resolve_threads(uint32_t num_threads) {
    if (num_threads > 0) {
        return num_threads;
    }
    const unsigned int hw = std::thread::hardware_concurrency();
    return hw > 0 ? hw : 1;
}

void check_vpx(vpx_codec_err_t err, const char* what) {
    if (err != VPX_CODEC_OK) {
        throw std::runtime_error(std::string("vpx ") + what + " failed: errcode=" +
                                 std::to_string(static_cast<int>(err)) + " (" +
                                 vpx_codec_err_to_string(err) + ")");
    }
}

std::vector<EncodeFrame> collect_cx_packets(vpx_codec_ctx_t* ctx) {
    std::vector<EncodeFrame> frames;
    vpx_codec_iter_t iter = nullptr;
    while (const vpx_codec_cx_pkt_t* pkt = vpx_codec_get_cx_data(ctx, &iter)) {
        if (pkt->kind == VPX_CODEC_CX_FRAME_PKT) {
            const auto& f = pkt->data.frame;
            EncodeFrame ef;
            const auto* ptr = static_cast<const uint8_t*>(f.buf);
            ef.data.assign(ptr, ptr + f.sz);
            ef.key = (f.flags & VPX_FRAME_IS_KEY) != 0;
            ef.pts = f.pts;
            frames.push_back(std::move(ef));
        }
    }
    return frames;
}

std::vector<Image> collect_decoded_images(vpx_codec_ctx_t* ctx) {
    std::vector<Image> out;
    vpx_codec_iter_t iter = nullptr;
    while (const vpx_image_t* img = vpx_codec_get_frame(ctx, &iter)) {
        out.emplace_back(static_cast<size_t>(img->d_w), static_cast<size_t>(img->d_h),
                         img->stride[0], img->stride[1], img->stride[2], img->planes[0],
                         img->planes[1], img->planes[2]);
    }
    return out;
}

}  // namespace

// --- Image --------------------------------------------------------------------

Image::Image(size_t width, size_t height, int stride_y, int stride_u, int stride_v,
             const uint8_t* plane_y, const uint8_t* plane_u, const uint8_t* plane_v)
    : width_(width), height_(height) {
    stride_[0] = stride_y;
    stride_[1] = stride_u;
    stride_[2] = stride_v;
    const size_t h_even = (height + 1) & ~size_t(1);
    const size_t y_bytes = static_cast<size_t>(stride_y) * h_even;
    const size_t u_bytes = static_cast<size_t>(stride_u) * (h_even >> 1);
    const size_t v_bytes = static_cast<size_t>(stride_v) * (h_even >> 1);
    if (plane_y && y_bytes > 0) {
        y_.assign(plane_y, plane_y + y_bytes);
    }
    if (plane_u && u_bytes > 0) {
        u_.assign(plane_u, plane_u + u_bytes);
    }
    if (plane_v && v_bytes > 0) {
        v_.assign(plane_v, plane_v + v_bytes);
    }
}

void Image::rgb(size_t stride_align, bool rgba, std::vector<uint8_t>& dst) const {
    if (is_null()) {
        dst.clear();
        return;
    }
    const size_t h = height_;
    const size_t align = stride_align > 0 ? stride_align : 1;
    const size_t w = (width_ + align - 1) & ~(align - 1);
    const size_t bps = rgba ? 4 : 3;
    dst.assign(h * w * bps, 0);
    if (rgba) {
        i420_to_argb(y_.data(), stride_[0], u_.data(), stride_[1], v_.data(), stride_[2],
                     dst.data(), static_cast<int>(w * bps), static_cast<int>(width_),
                     static_cast<int>(height_));
    } else {
        i420_to_raw(y_.data(), stride_[0], u_.data(), stride_[1], v_.data(), stride_[2],
                    dst.data(), static_cast<int>(w * bps), static_cast<int>(width_),
                    static_cast<int>(height_));
    }
}

// --- Encoder ------------------------------------------------------------------

struct Encoder::Impl {
    vpx_codec_ctx_t ctx{};
    bool initialized = false;
};

Encoder::Encoder(const Config& config, uint32_t num_threads)
    : impl_(std::make_unique<Impl>()), width_(config.width), height_(config.height) {
    auto* iface =
        (config.codec == VideoCodecId::VP8) ? vpx_codec_vp8_cx() : vpx_codec_vp9_cx();
    if (!iface) {
        throw std::runtime_error("vpx encoder interface unavailable");
    }

    vpx_codec_enc_cfg_t c{};
    check_vpx(vpx_codec_enc_config_default(iface, &c, 0), "enc_config_default");

    c.g_w = config.width;
    c.g_h = config.height;
    c.g_timebase.num = config.timebase[0];
    c.g_timebase.den = config.timebase[1];
    c.rc_target_bitrate = config.bitrate;
    c.rc_undershoot_pct = 95;
    c.rc_dropframe_thresh = 25;
    if (config.rc_min_quantizer > 0) {
        c.rc_min_quantizer = config.rc_min_quantizer;
    }
    if (config.rc_max_quantizer > 0) {
        c.rc_max_quantizer = config.rc_max_quantizer;
    }
    int speed = config.speed > 0 ? config.speed : 6;

    c.g_threads = resolve_threads(num_threads);
    c.g_lag_in_frames = 0;
    c.g_error_resilient = VPX_ERROR_RESILIENT_DEFAULT;
    c.rc_end_usage = VPX_CBR;
    c.kf_mode = VPX_KF_DISABLED;

    check_vpx(vpx_codec_enc_init(&impl_->ctx, iface, &c, 0), "enc_init");
    impl_->initialized = true;

    if (config.codec == VideoCodecId::VP9) {
        check_vpx(vpx_codec_control(&impl_->ctx, VP8E_SET_CPUUSED, speed), "VP8E_SET_CPUUSED");
#ifdef VP9E_SET_ROW_MT
        check_vpx(vpx_codec_control(&impl_->ctx, VP9E_SET_ROW_MT, 1), "VP9E_SET_ROW_MT");
#endif
        check_vpx(vpx_codec_control(&impl_->ctx, VP9E_SET_TILE_COLUMNS, 4),
                  "VP9E_SET_TILE_COLUMNS");
    }
}

Encoder::~Encoder() {
    if (impl_ && impl_->initialized) {
        vpx_codec_destroy(&impl_->ctx);
        impl_->initialized = false;
    }
}

Encoder::Encoder(Encoder&& other) noexcept = default;
Encoder& Encoder::operator=(Encoder&& other) noexcept = default;

std::vector<EncodeFrame> Encoder::encode(int64_t pts, const uint8_t* data, size_t len,
                                         size_t stride_align) {
    if (2 * len < 3 * width_ * height_) {
        throw std::invalid_argument("Encoder::encode: I420 buffer too small");
    }
    vpx_image_t image{};
    if (!vpx_img_wrap(&image, VPX_IMG_FMT_I420, static_cast<unsigned int>(width_),
                      static_cast<unsigned int>(height_), static_cast<unsigned int>(stride_align),
                      const_cast<unsigned char*>(data))) {
        throw std::runtime_error("vpx_img_wrap failed");
    }
    check_vpx(vpx_codec_encode(&impl_->ctx, &image, pts, 1, 0, VPX_DL_REALTIME), "encode");
    return collect_cx_packets(&impl_->ctx);
}

std::vector<EncodeFrame> Encoder::flush() {
    check_vpx(vpx_codec_encode(&impl_->ctx, nullptr, -1, 1, 0, VPX_DL_REALTIME), "flush");
    return collect_cx_packets(&impl_->ctx);
}

// --- Decoder ------------------------------------------------------------------

struct Decoder::Impl {
    vpx_codec_ctx_t ctx{};
    bool initialized = false;
};

Decoder::Decoder(VideoCodecId codec, uint32_t num_threads) : impl_(std::make_unique<Impl>()) {
    auto* iface =
        (codec == VideoCodecId::VP8) ? vpx_codec_vp8_dx() : vpx_codec_vp9_dx();
    if (!iface) {
        throw std::runtime_error("vpx decoder interface unavailable");
    }
    vpx_codec_dec_cfg_t cfg{};
    cfg.threads = resolve_threads(num_threads);
    cfg.w = 0;
    cfg.h = 0;
    check_vpx(vpx_codec_dec_init(&impl_->ctx, iface, &cfg, 0), "dec_init");
    impl_->initialized = true;
}

Decoder::~Decoder() {
    if (impl_ && impl_->initialized) {
        vpx_codec_destroy(&impl_->ctx);
        impl_->initialized = false;
    }
}

Decoder::Decoder(Decoder&& other) noexcept = default;
Decoder& Decoder::operator=(Decoder&& other) noexcept = default;

std::vector<Image> Decoder::decode(const uint8_t* data, size_t len) {
    check_vpx(vpx_codec_decode(&impl_->ctx, data, static_cast<unsigned int>(len), nullptr, 0),
              "decode");
    return collect_decoded_images(&impl_->ctx);
}

std::vector<Image> Decoder::flush() {
    check_vpx(vpx_codec_decode(&impl_->ctx, nullptr, 0, nullptr, 0), "dec_flush");
    return collect_decoded_images(&impl_->ctx);
}

std::vector<uint8_t> Decoder::decode2rgb(const uint8_t* data, size_t len, bool rgba) {
    Image img;
    for (auto& frame : decode(data, len)) {
        img = std::move(frame);
    }
    for (auto& frame : flush()) {
        img = std::move(frame);
    }
    std::vector<uint8_t> out;
    if (!img.is_null()) {
        img.rgb(1, rgba, out);
    }
    return out;
}

}  // namespace scrap
