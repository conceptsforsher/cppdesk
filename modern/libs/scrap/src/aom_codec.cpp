// SPDX-License-Identifier: AGPL-3.0-only
// aom_codec.cpp — AV1 encoder & decoder via libaom (translation of libs/scrap/src/common/aom.rs).
#include <scrap/modern_codecs.hpp>

#include <aom/aom_decoder.h>
#include <aom/aom_encoder.h>
#include <aom/aomcx.h>
#include <aom/aomdx.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace scrap {

namespace {

uint32_t get_aom_cpu_speed(uint32_t width, uint32_t height) {
    const uint64_t pixels = static_cast<uint64_t>(width) * height;
    if (pixels <= 320ULL * 180ULL) return 8;
    if (pixels <= 640ULL * 360ULL) return 9;
    return 10;
}

}  // namespace

std::string codec_format_name(CodecFormat fmt) {
    switch (fmt) {
        case CodecFormat::VP8: return "VP8";
        case CodecFormat::VP9: return "VP9";
        case CodecFormat::AV1: return "AV1";
        case CodecFormat::H264: return "H264";
        case CodecFormat::H265: return "H265";
    }
    return "VP9";
}

std::optional<CodecFormat> parse_codec_format(const std::string& name) {
    if (name == "VP8" || name == "vp8") return CodecFormat::VP8;
    if (name == "VP9" || name == "vp9") return CodecFormat::VP9;
    if (name == "AV1" || name == "av1") return CodecFormat::AV1;
    if (name == "H264" || name == "h264" || name == "AVC") return CodecFormat::H264;
    if (name == "H265" || name == "h265" || name == "HEVC") return CodecFormat::H265;
    return std::nullopt;
}

std::pair<uint32_t, uint32_t> AomEncoder::calc_q_values(float quality) {
    const float q = std::clamp(quality, 0.0f, 1.0f);
    const uint32_t q_max = static_cast<uint32_t>(std::round(56.0f - q * 32.0f));
    const uint32_t q_min = std::min<uint32_t>(q_max, std::max<uint32_t>(4u, q_max / 3));
    return {q_min, std::clamp(q_max, 4u, 63u)};
}

uint32_t AomEncoder::calc_bitrate_kbps(uint32_t width, uint32_t height, float quality) {
    const float q = std::clamp(quality, 0.1f, 2.0f);
    const double pixels = static_cast<double>(width) * static_cast<double>(height);
    const double base = std::max(200.0, (pixels / (1920.0 * 1080.0)) * 2000.0);
    return static_cast<uint32_t>(std::clamp(base * q, 150.0, 20000.0));
}

struct AomEncoder::Impl {
    aom_codec_ctx_t ctx{};
    aom_codec_enc_cfg_t cfg{};
    bool initialized = false;

    ~Impl() {
        if (initialized) aom_codec_destroy(&ctx);
    }
};

AomEncoder::AomEncoder(const AomEncoderConfig& config)
    : impl_(std::make_unique<Impl>()),
      width_(config.width),
      height_(config.height),
      i444_(config.i444) {
    if (width_ == 0 || height_ == 0) {
        throw std::invalid_argument("AomEncoder requires non-zero width and height");
    }
    aom_codec_iface_t* iface = aom_codec_av1_cx();
    if (!iface) throw std::runtime_error("libaom AV1 encoder interface unavailable");

    if (aom_codec_enc_config_default(iface, &impl_->cfg, AOM_USAGE_REALTIME) != AOM_CODEC_OK) {
        throw std::runtime_error("aom_codec_enc_config_default failed");
    }
    impl_->cfg.g_w = width_;
    impl_->cfg.g_h = height_;
    impl_->cfg.g_threads = std::max<uint32_t>(1u, std::min<uint32_t>(config.threads, 16u));
    impl_->cfg.g_timebase.num = 1;
    impl_->cfg.g_timebase.den = 1000;
    impl_->cfg.g_input_bit_depth = 8;
    impl_->cfg.g_bit_depth = AOM_BITS_8;
    impl_->cfg.g_usage = AOM_USAGE_REALTIME;
    impl_->cfg.g_pass = AOM_RC_ONE_PASS;
    impl_->cfg.g_lag_in_frames = 0;
    impl_->cfg.g_error_resilient = 0;
    impl_->cfg.g_profile = i444_ ? 1 : 0;
    impl_->cfg.rc_end_usage = AOM_CBR;
    const auto [q_min, q_max] = calc_q_values(config.quality);
    impl_->cfg.rc_min_quantizer = q_min;
    impl_->cfg.rc_max_quantizer = q_max;
    impl_->cfg.rc_target_bitrate = calc_bitrate_kbps(width_, height_, config.quality);
    impl_->cfg.rc_undershoot_pct = 50;
    impl_->cfg.rc_overshoot_pct = 50;
    impl_->cfg.rc_buf_initial_sz = 600;
    impl_->cfg.rc_buf_optimal_sz = 600;
    impl_->cfg.rc_buf_sz = 1000;
    if (config.keyframe_interval.has_value()) {
        impl_->cfg.kf_mode = AOM_KF_AUTO;
        impl_->cfg.kf_min_dist = 0;
        impl_->cfg.kf_max_dist = static_cast<unsigned int>(*config.keyframe_interval);
    } else {
        impl_->cfg.kf_mode = AOM_KF_DISABLED;
    }

    if (aom_codec_enc_init(&impl_->ctx, iface, &impl_->cfg, 0) != AOM_CODEC_OK) {
        throw std::runtime_error(std::string("aom_codec_enc_init failed: ") +
                                 aom_codec_error(&impl_->ctx));
    }
    impl_->initialized = true;

    (void)aom_codec_control(&impl_->ctx, AOME_SET_CPUUSED,
                            static_cast<int>(get_aom_cpu_speed(width_, height_)));
    (void)aom_codec_control(&impl_->ctx, AV1E_SET_ENABLE_CDEF, 1);
    (void)aom_codec_control(&impl_->ctx, AV1E_SET_ENABLE_TPL_MODEL, 0);
    (void)aom_codec_control(&impl_->ctx, AV1E_SET_DELTAQ_MODE, 0);
    (void)aom_codec_control(&impl_->ctx, AV1E_SET_ENABLE_ORDER_HINT, 0);
    (void)aom_codec_control(&impl_->ctx, AV1E_SET_AQ_MODE, 3);
    (void)aom_codec_control(&impl_->ctx, AV1E_SET_ROW_MT, 1);
    (void)aom_codec_control(&impl_->ctx, AV1E_SET_TUNE_CONTENT, AOM_CONTENT_SCREEN);
}

AomEncoder::~AomEncoder() = default;
AomEncoder::AomEncoder(AomEncoder&&) noexcept = default;
AomEncoder& AomEncoder::operator=(AomEncoder&&) noexcept = default;

void AomEncoder::set_quality(float quality) {
    if (!impl_ || !impl_->initialized) return;
    const auto [q_min, q_max] = calc_q_values(quality);
    impl_->cfg.rc_min_quantizer = q_min;
    impl_->cfg.rc_max_quantizer = q_max;
    impl_->cfg.rc_target_bitrate = calc_bitrate_kbps(width_, height_, quality);
    (void)aom_codec_enc_config_set(&impl_->ctx, &impl_->cfg);
}

std::vector<EncodeFrame> AomEncoder::encode(int64_t pts_ms,
                                            const uint8_t* yuv_data,
                                            size_t len,
                                            bool force_keyframe) {
    if (!impl_ || !impl_->initialized) throw std::runtime_error("AomEncoder not initialized");

    aom_image_t img{};
    if (i444_) {
        const size_t plane_sz = static_cast<size_t>(width_) * height_;
        if (len < plane_sz * 3) throw std::invalid_argument("AomEncoder I444 input buffer too small");
        aom_img_wrap(&img, AOM_IMG_FMT_I444, width_, height_, 1,
                     const_cast<unsigned char*>(yuv_data));
        img.planes[0] = const_cast<unsigned char*>(yuv_data);
        img.planes[1] = const_cast<unsigned char*>(yuv_data + plane_sz);
        img.planes[2] = const_cast<unsigned char*>(yuv_data + plane_sz * 2);
        img.stride[0] = static_cast<int>(width_);
        img.stride[1] = static_cast<int>(width_);
        img.stride[2] = static_cast<int>(width_);
    } else {
        const auto layout = get_vpx_i420_stride(width_, height_, kStrideAlign);
        const size_t uv_h = (height_ + 1) / 2;
        const size_t needed = layout.v_offset + layout.stride_uv * uv_h;
        if (len < needed) {
            // Also accept tightly packed I420 buffers.
            const size_t packed_y = static_cast<size_t>(width_) * height_;
            const size_t packed_uv = ((width_ + 1) / 2) * uv_h;
            if (len < packed_y + packed_uv * 2) {
                throw std::invalid_argument("AomEncoder I420 input buffer too small");
            }
            aom_img_wrap(&img, AOM_IMG_FMT_I420, width_, height_, 1,
                         const_cast<unsigned char*>(yuv_data));
            img.planes[0] = const_cast<unsigned char*>(yuv_data);
            img.planes[1] = const_cast<unsigned char*>(yuv_data + packed_y);
            img.planes[2] = const_cast<unsigned char*>(yuv_data + packed_y + packed_uv);
            img.stride[0] = static_cast<int>(width_);
            img.stride[1] = static_cast<int>((width_ + 1) / 2);
            img.stride[2] = static_cast<int>((width_ + 1) / 2);
        } else {
            aom_img_wrap(&img, AOM_IMG_FMT_I420, width_, height_, 1,
                         const_cast<unsigned char*>(yuv_data));
            img.planes[0] = const_cast<unsigned char*>(yuv_data);
            img.planes[1] = const_cast<unsigned char*>(yuv_data + layout.u_offset);
            img.planes[2] = const_cast<unsigned char*>(yuv_data + layout.v_offset);
            img.stride[0] = static_cast<int>(layout.stride_y);
            img.stride[1] = static_cast<int>(layout.stride_uv);
            img.stride[2] = static_cast<int>(layout.stride_uv);
        }
    }

    const aom_enc_frame_flags_t flags = force_keyframe ? AOM_EFLAG_FORCE_KF : 0;
    if (aom_codec_encode(&impl_->ctx, &img, pts_ms, 1, flags) != AOM_CODEC_OK) {
        throw std::runtime_error(std::string("aom_codec_encode failed: ") +
                                 aom_codec_error(&impl_->ctx));
    }

    std::vector<EncodeFrame> frames;
    aom_codec_iter_t iter = nullptr;
    while (const aom_codec_cx_pkt_t* pkt = aom_codec_get_cx_data(&impl_->ctx, &iter)) {
        if (pkt->kind == AOM_CODEC_CX_FRAME_PKT) {
            EncodeFrame f;
            const auto* buf = static_cast<const uint8_t*>(pkt->data.frame.buf);
            f.data.assign(buf, buf + pkt->data.frame.sz);
            f.key = (pkt->data.frame.flags & AOM_FRAME_IS_KEY) != 0;
            f.pts = pkt->data.frame.pts;
            frames.push_back(std::move(f));
        }
    }
    return frames;
}

std::vector<EncodeFrame> AomEncoder::flush() {
    if (!impl_ || !impl_->initialized) return {};
    if (aom_codec_encode(&impl_->ctx, nullptr, 0, 0, 0) != AOM_CODEC_OK) return {};
    std::vector<EncodeFrame> frames;
    aom_codec_iter_t iter = nullptr;
    while (const aom_codec_cx_pkt_t* pkt = aom_codec_get_cx_data(&impl_->ctx, &iter)) {
        if (pkt->kind == AOM_CODEC_CX_FRAME_PKT) {
            EncodeFrame f;
            const auto* buf = static_cast<const uint8_t*>(pkt->data.frame.buf);
            f.data.assign(buf, buf + pkt->data.frame.sz);
            f.key = (pkt->data.frame.flags & AOM_FRAME_IS_KEY) != 0;
            f.pts = pkt->data.frame.pts;
            frames.push_back(std::move(f));
        }
    }
    return frames;
}

// --- AomDecoder -------------------------------------------------------------

struct AomDecoder::Impl {
    aom_codec_ctx_t ctx{};
    bool initialized = false;
    ~Impl() {
        if (initialized) aom_codec_destroy(&ctx);
    }
};

AomDecoder::AomDecoder(uint32_t threads) : impl_(std::make_unique<Impl>()) {
    aom_codec_iface_t* iface = aom_codec_av1_dx();
    if (!iface) throw std::runtime_error("libaom AV1 decoder interface unavailable");
    aom_codec_dec_cfg_t cfg{};
    cfg.threads = std::max<uint32_t>(1u, std::min<uint32_t>(threads, 16u));
    if (aom_codec_dec_init(&impl_->ctx, iface, &cfg, 0) != AOM_CODEC_OK) {
        throw std::runtime_error(std::string("aom_codec_dec_init failed: ") +
                                 aom_codec_error(&impl_->ctx));
    }
    impl_->initialized = true;
}

AomDecoder::~AomDecoder() = default;
AomDecoder::AomDecoder(AomDecoder&&) noexcept = default;
AomDecoder& AomDecoder::operator=(AomDecoder&&) noexcept = default;

std::vector<Image> AomDecoder::decode(const uint8_t* data, size_t len) {
    if (!impl_ || !impl_->initialized) throw std::runtime_error("AomDecoder not initialized");
    if (aom_codec_decode(&impl_->ctx, data, len, nullptr) != AOM_CODEC_OK) {
        throw std::runtime_error(std::string("aom_codec_decode failed: ") +
                                 aom_codec_error(&impl_->ctx));
    }
    std::vector<Image> out;
    aom_codec_iter_t iter = nullptr;
    while (aom_image_t* img = aom_codec_get_frame(&impl_->ctx, &iter)) {
        out.emplace_back(img->d_w, img->d_h, img->stride[0], img->stride[1], img->stride[2],
                         img->planes[0], img->planes[1], img->planes[2]);
    }
    return out;
}

}  // namespace scrap
