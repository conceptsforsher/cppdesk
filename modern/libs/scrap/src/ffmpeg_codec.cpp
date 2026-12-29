// SPDX-License-Identifier: AGPL-3.0-only
// ffmpeg_codec.cpp — H.264/H.265 codecs via libavcodec + I444 color conversion.
#include <scrap/modern_codecs.hpp>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace scrap {

namespace {

inline uint8_t clamp_u8(int v) {
    return static_cast<uint8_t>(std::clamp(v, 0, 255));
}

const AVCodec* find_h264_encoder() {
    for (const char* name : {"libx264", "h264_vaapi", "h264_nvenc", "libopenh264"}) {
        if (const AVCodec* c = avcodec_find_encoder_by_name(name)) return c;
    }
    return avcodec_find_encoder(AV_CODEC_ID_H264);
}

const AVCodec* find_h265_encoder() {
    for (const char* name : {"libx265", "hevc_vaapi", "hevc_nvenc"}) {
        if (const AVCodec* c = avcodec_find_encoder_by_name(name)) return c;
    }
    return avcodec_find_encoder(AV_CODEC_ID_HEVC);
}

}  // namespace

void bgra_to_i444(size_t width, size_t height, const uint8_t* src_bgra,
                  std::vector<uint8_t>& dst_i444) {
    const size_t n = width * height;
    dst_i444.resize(n * 3);
    uint8_t* py = dst_i444.data();
    uint8_t* pu = py + n;
    uint8_t* pv = pu + n;
    for (size_t i = 0; i < n; ++i) {
        const int b = src_bgra[i * 4 + 0];
        const int g = src_bgra[i * 4 + 1];
        const int r = src_bgra[i * 4 + 2];
        // BT.601 studio-range RGB -> YUV444
        py[i] = clamp_u8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
        pu[i] = clamp_u8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
        pv[i] = clamp_u8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
    }
}

void i444_to_bgra(size_t width, size_t height, const uint8_t* src_i444,
                  std::vector<uint8_t>& dst_bgra) {
    const size_t n = width * height;
    dst_bgra.resize(n * 4);
    const uint8_t* py = src_i444;
    const uint8_t* pu = py + n;
    const uint8_t* pv = pu + n;
    for (size_t i = 0; i < n; ++i) {
        const int c = static_cast<int>(py[i]) - 16;
        const int d = static_cast<int>(pu[i]) - 128;
        const int e = static_cast<int>(pv[i]) - 128;
        const int r = (298 * c + 409 * e + 128) >> 8;
        const int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
        const int b = (298 * c + 516 * d + 128) >> 8;
        dst_bgra[i * 4 + 0] = clamp_u8(b);
        dst_bgra[i * 4 + 1] = clamp_u8(g);
        dst_bgra[i * 4 + 2] = clamp_u8(r);
        dst_bgra[i * 4 + 3] = 255;
    }
}

FfmpegCodecAvailability probe_ffmpeg_codecs() {
    FfmpegCodecAvailability av;
    if (const AVCodec* enc = find_h264_encoder()) {
        av.h264_encode = true;
        av.h264_encoder_name = enc->name ? enc->name : "h264";
    }
    av.h264_decode = (avcodec_find_decoder(AV_CODEC_ID_H264) != nullptr);
    if (const AVCodec* enc = find_h265_encoder()) {
        av.h265_encode = true;
        av.h265_encoder_name = enc->name ? enc->name : "hevc";
    }
    av.h265_decode = (avcodec_find_decoder(AV_CODEC_ID_HEVC) != nullptr);
    return av;
}

struct FfmpegEncoder::Impl {
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* pkt = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;

    ~Impl() {
        if (pkt) av_packet_free(&pkt);
        if (frame) av_frame_free(&frame);
        if (ctx) avcodec_free_context(&ctx);
    }
};

FfmpegEncoder::FfmpegEncoder(CodecFormat fmt, uint32_t width, uint32_t height,
                             uint32_t bitrate_kbps, uint32_t fps, uint32_t threads)
    : impl_(std::make_unique<Impl>()) {
    impl_->width = width;
    impl_->height = height;
    const AVCodec* codec =
        (fmt == CodecFormat::H265) ? find_h265_encoder() : find_h264_encoder();
    if (!codec) {
        throw std::runtime_error("FFmpeg encoder unavailable for " + codec_format_name(fmt));
    }
    impl_->ctx = avcodec_alloc_context3(codec);
    if (!impl_->ctx) throw std::runtime_error("avcodec_alloc_context3 failed");
    impl_->ctx->width = static_cast<int>(width);
    impl_->ctx->height = static_cast<int>(height);
    impl_->ctx->time_base = AVRational{1, static_cast<int>(std::max(1u, fps))};
    impl_->ctx->framerate = AVRational{static_cast<int>(std::max(1u, fps)), 1};
    impl_->ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    impl_->ctx->bit_rate = static_cast<int64_t>(bitrate_kbps) * 1000;
    impl_->ctx->gop_size = 60;
    impl_->ctx->max_b_frames = 0;
    impl_->ctx->thread_count = static_cast<int>(std::max(1u, threads));
    (void)av_opt_set(impl_->ctx->priv_data, "preset", "ultrafast", 0);
    (void)av_opt_set(impl_->ctx->priv_data, "tune", "zerolatency", 0);

    if (avcodec_open2(impl_->ctx, codec, nullptr) < 0) {
        throw std::runtime_error("avcodec_open2 failed for " + std::string(codec->name));
    }
    impl_->frame = av_frame_alloc();
    impl_->pkt = av_packet_alloc();
    if (!impl_->frame || !impl_->pkt) throw std::runtime_error("av_frame_alloc/av_packet_alloc failed");
    impl_->frame->format = impl_->ctx->pix_fmt;
    impl_->frame->width = impl_->ctx->width;
    impl_->frame->height = impl_->ctx->height;
    if (av_frame_get_buffer(impl_->frame, 32) < 0) {
        throw std::runtime_error("av_frame_get_buffer failed");
    }
}

FfmpegEncoder::~FfmpegEncoder() = default;
FfmpegEncoder::FfmpegEncoder(FfmpegEncoder&&) noexcept = default;
FfmpegEncoder& FfmpegEncoder::operator=(FfmpegEncoder&&) noexcept = default;

std::vector<EncodeFrame> FfmpegEncoder::encode_i420(int64_t pts, const uint8_t* i420_data,
                                                    size_t len, bool force_keyframe) {
    if (av_frame_make_writable(impl_->frame) < 0) {
        throw std::runtime_error("av_frame_make_writable failed");
    }
    const auto layout = get_vpx_i420_stride(impl_->width, impl_->height, kStrideAlign);
    const size_t uv_h = (impl_->height + 1) / 2;
    const size_t uv_w = (impl_->width + 1) / 2;
    const bool aligned = (len >= layout.v_offset + layout.stride_uv * uv_h);

    const uint8_t* src_y = i420_data;
    const size_t sy = aligned ? layout.stride_y : impl_->width;
    const uint8_t* src_u = aligned ? (i420_data + layout.u_offset) : (i420_data + impl_->width * impl_->height);
    const size_t su = aligned ? layout.stride_uv : uv_w;
    const uint8_t* src_v = aligned ? (i420_data + layout.v_offset) : (src_u + uv_w * uv_h);

    for (uint32_t r = 0; r < impl_->height; ++r) {
        std::memcpy(impl_->frame->data[0] + r * impl_->frame->linesize[0], src_y + r * sy, impl_->width);
    }
    for (size_t r = 0; r < uv_h; ++r) {
        std::memcpy(impl_->frame->data[1] + r * impl_->frame->linesize[1], src_u + r * su, uv_w);
        std::memcpy(impl_->frame->data[2] + r * impl_->frame->linesize[2], src_v + r * su, uv_w);
    }
    impl_->frame->pts = pts;
    impl_->frame->pict_type = force_keyframe ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;

    if (avcodec_send_frame(impl_->ctx, impl_->frame) < 0) {
        throw std::runtime_error("avcodec_send_frame failed");
    }
    std::vector<EncodeFrame> out;
    while (avcodec_receive_packet(impl_->ctx, impl_->pkt) == 0) {
        EncodeFrame ef;
        ef.data.assign(impl_->pkt->data, impl_->pkt->data + impl_->pkt->size);
        ef.key = (impl_->pkt->flags & AV_PKT_FLAG_KEY) != 0;
        ef.pts = impl_->pkt->pts;
        out.push_back(std::move(ef));
        av_packet_unref(impl_->pkt);
    }
    return out;
}

std::vector<EncodeFrame> FfmpegEncoder::flush() {
    std::vector<EncodeFrame> out;
    if (!impl_ || !impl_->ctx) return out;
    if (avcodec_send_frame(impl_->ctx, nullptr) < 0) return out;
    while (avcodec_receive_packet(impl_->ctx, impl_->pkt) == 0) {
        EncodeFrame ef;
        ef.data.assign(impl_->pkt->data, impl_->pkt->data + impl_->pkt->size);
        ef.key = (impl_->pkt->flags & AV_PKT_FLAG_KEY) != 0;
        ef.pts = impl_->pkt->pts;
        out.push_back(std::move(ef));
        av_packet_unref(impl_->pkt);
    }
    return out;
}

// --- FfmpegDecoder ----------------------------------------------------------

struct FfmpegDecoder::Impl {
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* pkt = nullptr;

    ~Impl() {
        if (pkt) av_packet_free(&pkt);
        if (frame) av_frame_free(&frame);
        if (ctx) avcodec_free_context(&ctx);
    }
};

FfmpegDecoder::FfmpegDecoder(CodecFormat fmt, uint32_t threads) : impl_(std::make_unique<Impl>()) {
    const AVCodecID id = (fmt == CodecFormat::H265) ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
    const AVCodec* codec = avcodec_find_decoder(id);
    if (!codec) throw std::runtime_error("FFmpeg decoder unavailable for " + codec_format_name(fmt));
    impl_->ctx = avcodec_alloc_context3(codec);
    if (!impl_->ctx) throw std::runtime_error("avcodec_alloc_context3 failed");
    impl_->ctx->thread_count = static_cast<int>(std::max(1u, threads));
    if (avcodec_open2(impl_->ctx, codec, nullptr) < 0) {
        throw std::runtime_error("avcodec_open2 decoder failed");
    }
    impl_->frame = av_frame_alloc();
    impl_->pkt = av_packet_alloc();
}

FfmpegDecoder::~FfmpegDecoder() = default;
FfmpegDecoder::FfmpegDecoder(FfmpegDecoder&&) noexcept = default;
FfmpegDecoder& FfmpegDecoder::operator=(FfmpegDecoder&&) noexcept = default;

std::vector<Image> FfmpegDecoder::decode(const uint8_t* data, size_t len) {
    impl_->pkt->data = const_cast<uint8_t*>(data);
    impl_->pkt->size = static_cast<int>(len);
    if (avcodec_send_packet(impl_->ctx, impl_->pkt) < 0) {
        return {};
    }
    std::vector<Image> out;
    while (avcodec_receive_frame(impl_->ctx, impl_->frame) == 0) {
        out.emplace_back(static_cast<size_t>(impl_->frame->width),
                         static_cast<size_t>(impl_->frame->height),
                         impl_->frame->linesize[0], impl_->frame->linesize[1], impl_->frame->linesize[2],
                         impl_->frame->data[0], impl_->frame->data[1], impl_->frame->data[2]);
        av_frame_unref(impl_->frame);
    }
    return out;
}

std::vector<Image> FfmpegDecoder::flush() {
    std::vector<Image> out;
    if (!impl_ || !impl_->ctx) return out;
    (void)avcodec_send_packet(impl_->ctx, nullptr);
    while (avcodec_receive_frame(impl_->ctx, impl_->frame) == 0) {
        out.emplace_back(static_cast<size_t>(impl_->frame->width),
                         static_cast<size_t>(impl_->frame->height),
                         impl_->frame->linesize[0], impl_->frame->linesize[1], impl_->frame->linesize[2],
                         impl_->frame->data[0], impl_->frame->data[1], impl_->frame->data[2]);
        av_frame_unref(impl_->frame);
    }
    return out;
}

}  // namespace scrap
