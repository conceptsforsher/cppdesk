// SPDX-License-Identifier: AGPL-3.0-only
// camera_service.cpp — C++20 implementation of modern src/server/camera_service.rs
// (Linux V4L2 webcam capture, YUYV/RGB24 -> I420 conversion, multi-subscriber VP9/AV1 streaming).
#include <rustdesk/server/camera_service.hpp>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/videodev2.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace rustdesk::server {

namespace {

inline uint8_t clamp_u8(int v) {
    return static_cast<uint8_t>(std::clamp(v, 0, 255));
}

}  // namespace

void yuyv_to_i420(uint32_t width, uint32_t height, const uint8_t* yuyv, size_t yuyv_len,
                  std::vector<uint8_t>& out_i420) {
    const size_t y_size = static_cast<size_t>(width) * static_cast<size_t>(height);
    const size_t uv_w = (width + 1) / 2;
    const size_t uv_h = (height + 1) / 2;
    const size_t uv_size = uv_w * uv_h;
    out_i420.assign(y_size + uv_size * 2, 128);
    if (!yuyv || yuyv_len < y_size * 2) return;

    uint8_t* dst_y = out_i420.data();
    uint8_t* dst_u = out_i420.data() + y_size;
    uint8_t* dst_v = dst_u + uv_size;

    for (uint32_t row = 0; row < height; ++row) {
        const uint8_t* src = yuyv + static_cast<size_t>(row) * width * 2;
        for (uint32_t col = 0; col + 1 < width; col += 2) {
            const uint8_t y0 = src[col * 2 + 0];
            const uint8_t u = src[col * 2 + 1];
            const uint8_t y1 = src[col * 2 + 2];
            const uint8_t v = src[col * 2 + 3];
            dst_y[static_cast<size_t>(row) * width + col] = y0;
            dst_y[static_cast<size_t>(row) * width + col + 1] = y1;
            if ((row & 1u) == 0) {
                const size_t uv_idx = (static_cast<size_t>(row / 2) * uv_w) + (col / 2);
                dst_u[uv_idx] = u;
                dst_v[uv_idx] = v;
            }
        }
    }
}

void rgb24_to_i420(uint32_t width, uint32_t height, const uint8_t* rgb, size_t rgb_len,
                   std::vector<uint8_t>& out_i420) {
    const size_t y_size = static_cast<size_t>(width) * static_cast<size_t>(height);
    const size_t uv_w = (width + 1) / 2;
    const size_t uv_h = (height + 1) / 2;
    const size_t uv_size = uv_w * uv_h;
    out_i420.assign(y_size + uv_size * 2, 128);
    if (!rgb || rgb_len < y_size * 3) return;

    uint8_t* dst_y = out_i420.data();
    uint8_t* dst_u = out_i420.data() + y_size;
    uint8_t* dst_v = dst_u + uv_size;

    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const size_t off = (static_cast<size_t>(y) * width + x) * 3;
            const int r = rgb[off + 0];
            const int g = rgb[off + 1];
            const int b = rgb[off + 2];
            const int yy = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
            dst_y[static_cast<size_t>(y) * width + x] = clamp_u8(yy);
            if ((y & 1u) == 0 && (x & 1u) == 0) {
                const int uu = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
                const int vv = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
                const size_t uv_idx = static_cast<size_t>(y / 2) * uv_w + (x / 2);
                dst_u[uv_idx] = clamp_u8(uu);
                dst_v[uv_idx] = clamp_u8(vv);
            }
        }
    }
}

std::optional<RawYuvFrame> CameraService::grab_v4l2_frame(const std::string& device_path,
                                                          uint32_t req_w, uint32_t req_h) {
#ifdef __linux__
    const int fd = ::open(device_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return std::nullopt;

    v4l2_format fmt{};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = req_w;
    fmt.fmt.pix.height = req_h;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (::ioctl(fd, VIDIOC_S_FMT, &fmt) < 0) {
        ::close(fd);
        return std::nullopt;
    }

    v4l2_requestbuffers req{};
    req.count = 1;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (::ioctl(fd, VIDIOC_REQBUFS, &req) < 0 || req.count < 1) {
        ::close(fd);
        return std::nullopt;
    }

    v4l2_buffer buf{};
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = 0;
    if (::ioctl(fd, VIDIOC_QUERYBUF, &buf) < 0) {
        ::close(fd);
        return std::nullopt;
    }

    void* mapped = ::mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, buf.m.offset);
    if (mapped == MAP_FAILED) {
        ::close(fd);
        return std::nullopt;
    }

    std::optional<RawYuvFrame> out;
    if (::ioctl(fd, VIDIOC_QBUF, &buf) == 0) {
        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (::ioctl(fd, VIDIOC_STREAMON, &type) == 0) {
            for (int tries = 0; tries < 20; ++tries) {
                if (::ioctl(fd, VIDIOC_DQBUF, &buf) == 0) {
                    RawYuvFrame frame;
                    frame.width = fmt.fmt.pix.width;
                    frame.height = fmt.fmt.pix.height;
                    yuyv_to_i420(frame.width, frame.height, static_cast<const uint8_t*>(mapped),
                                 buf.bytesused, frame.i420);
                    out = std::move(frame);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            (void)::ioctl(fd, VIDIOC_STREAMOFF, &type);
        }
    }

    ::munmap(mapped, buf.length);
    ::close(fd);
    return out;
#else
    (void)device_path;
    (void)req_w;
    (void)req_h;
    return std::nullopt;
#endif
}

struct CameraService::Impl {
    struct Sub {
        int32_t conn_id = 0;
        uint32_t camera_idx = 0;
        scrap::CodecFormat codec = scrap::CodecFormat::VP9;
        CameraFrameSinkFn sink;
        uint32_t enc_w = 0;
        uint32_t enc_h = 0;
        bool need_key = true;
        std::unique_ptr<scrap::Encoder> vpx;
        std::unique_ptr<scrap::AomEncoder> aom;
    };

    CameraFrameSourceFn custom_source;
    mutable std::mutex mu;
    std::unordered_map<int32_t, std::unique_ptr<Sub>> subs;
    int64_t pts = 0;
    std::atomic<bool> running{false};
    std::thread pump_thread;

    void ensure_enc(Sub& s, uint32_t w, uint32_t h) {
        if (s.enc_w == w && s.enc_h == h && (s.vpx || s.aom)) return;
        s.vpx.reset();
        s.aom.reset();
        s.enc_w = w;
        s.enc_h = h;
        s.need_key = true;
        if (s.codec == scrap::CodecFormat::AV1) {
            scrap::AomEncoderConfig cfg;
            cfg.width = w;
            cfg.height = h;
            cfg.quality = 0.6f;
            cfg.threads = 2;
            s.aom = std::make_unique<scrap::AomEncoder>(cfg);
        } else {
            scrap::Config cfg;
            cfg.width = w;
            cfg.height = h;
            cfg.bitrate = 800;
            cfg.codec = (s.codec == scrap::CodecFormat::VP8) ? scrap::VideoCodecId::VP8
                                                             : scrap::VideoCodecId::VP9;
            s.vpx = std::make_unique<scrap::Encoder>(cfg, 2);
        }
    }
};

CameraService::CameraService(CameraFrameSourceFn custom_source)
    : impl_(std::make_unique<Impl>()) {
    impl_->custom_source = std::move(custom_source);
}

CameraService::~CameraService() { stop(); }

std::vector<scrap::CameraInfo> CameraService::list_cameras() const {
    auto cams = scrap::enumerate_v4l2_cameras();
    if (cams.empty() && impl_->custom_source) {
        scrap::CameraInfo ci;
        ci.index = 0;
        ci.device_path = "virtual://camera0";
        ci.name = "Virtual Test Camera";
        ci.driver = "cppdesk-virtual";
        ci.width = 640;
        ci.height = 480;
        cams.push_back(std::move(ci));
    }
    return cams;
}

void CameraService::add_subscriber(int32_t conn_id, uint32_t camera_idx, scrap::CodecFormat codec,
                                   CameraFrameSinkFn sink) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto s = std::make_unique<Impl::Sub>();
    s->conn_id = conn_id;
    s->camera_idx = camera_idx;
    s->codec = codec;
    s->sink = std::move(sink);
    impl_->subs[conn_id] = std::move(s);
}

void CameraService::remove_subscriber(int32_t conn_id) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->subs.erase(conn_id);
}

void CameraService::switch_camera(int32_t conn_id, uint32_t camera_idx) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->subs.find(conn_id);
    if (it != impl_->subs.end()) {
        it->second->camera_idx = camera_idx;
        it->second->enc_w = 0;
        it->second->enc_h = 0;
        it->second->need_key = true;
    }
}

size_t CameraService::subscriber_count() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->subs.size();
}

size_t CameraService::pump_once() {
    std::vector<std::tuple<int32_t, CameraFrameSinkFn, hbb::Message>> batch;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->subs.empty()) return 0;
        const auto cams = scrap::enumerate_v4l2_cameras();
        std::unordered_map<uint32_t, RawYuvFrame> frames;
        const int64_t pts = impl_->pts++;

        for (auto& [cid, sub] : impl_->subs) {
            if (!sub->sink) continue;
            auto fit = frames.find(sub->camera_idx);
            if (fit == frames.end()) {
                std::optional<RawYuvFrame> f;
                if (impl_->custom_source) {
                    f = impl_->custom_source(sub->camera_idx);
                } else if (sub->camera_idx < cams.size()) {
                    f = grab_v4l2_frame(cams[sub->camera_idx].device_path);
                }
                if (!f.has_value() || f->width == 0 || f->height == 0) continue;
                fit = frames.emplace(sub->camera_idx, std::move(*f)).first;
            }
            const auto& f = fit->second;
            impl_->ensure_enc(*sub, f.width, f.height);

            hbb::Message msg;
            auto* vf = msg.mutable_video_frame();
            vf->set_display(static_cast<int32_t>(sub->camera_idx));
            size_t total = 0;
            if (sub->aom) {
                auto pkts = sub->aom->encode(pts, f.i420.data(), f.i420.size(), sub->need_key);
                auto* av1s = vf->mutable_av1s();
                for (const auto& p : pkts) {
                    auto* ef = av1s->add_frames();
                    ef->set_data(p.data.data(), p.data.size());
                    ef->set_key(p.key);
                    ef->set_pts(p.pts);
                    total += p.data.size();
                }
            } else if (sub->vpx) {
                auto pkts = sub->vpx->encode(pts, f.i420);
                auto* list = (sub->codec == scrap::CodecFormat::VP8) ? vf->mutable_vp8s()
                                                                     : vf->mutable_vp9s();
                for (const auto& p : pkts) {
                    auto* ef = list->add_frames();
                    ef->set_data(p.data.data(), p.data.size());
                    ef->set_key(p.key);
                    ef->set_pts(p.pts);
                    total += p.data.size();
                }
            }
            if (total > 0) {
                sub->need_key = false;
                batch.emplace_back(cid, sub->sink, std::move(msg));
            }
        }
    }
    for (auto& [cid, sink, msg] : batch) {
        if (sink) sink(cid, msg);
    }
    return batch.size();
}

void CameraService::start(uint32_t fps) {
    if (impl_->running.exchange(true, std::memory_order_acq_rel)) return;
    const uint32_t ms = std::max<uint32_t>(16, 1000u / std::max<uint32_t>(1, fps));
    impl_->pump_thread = std::thread([this, ms]() {
        while (impl_->running.load(std::memory_order_acquire)) {
            (void)pump_once();
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        }
    });
}

void CameraService::stop() {
    impl_->running.store(false, std::memory_order_release);
    if (impl_->pump_thread.joinable()) impl_->pump_thread.join();
}

bool CameraService::is_running() const { return impl_->running.load(std::memory_order_acquire); }

}  // namespace rustdesk::server
