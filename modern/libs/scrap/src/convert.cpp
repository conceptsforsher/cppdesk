// SPDX-License-Identifier: AGPL-3.0-only
// convert.cpp — port of libs/scrap/src/common/convert.rs.
// Uses libyuv when available (SCRAP_HAVE_LIBYUV), otherwise an exact
// BT.601 implementation in C++.
#include <scrap/scrap.hpp>

#include <vpx/vpx_image.h>

#ifdef SCRAP_HAVE_LIBYUV
#include <libyuv.h>
#endif

#include <algorithm>
#include <cstring>

namespace scrap {
namespace {

inline uint8_t clamp_u8(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return static_cast<uint8_t>(v);
}

}  // namespace

VpxI420Layout get_vpx_i420_stride(size_t width, size_t height, size_t stride_align) {
    vpx_image_t img{};
    unsigned char dummy = 0;
    vpx_img_wrap(&img, VPX_IMG_FMT_I420, static_cast<unsigned int>(width),
                 static_cast<unsigned int>(height), static_cast<unsigned int>(stride_align),
                 &dummy);
    VpxI420Layout out;
    out.w = img.w;
    out.h = img.h;
    out.stride_y = static_cast<size_t>(img.stride[0]);
    out.stride_uv = static_cast<size_t>(img.stride[1]);
    out.u_offset = static_cast<size_t>(img.planes[1] - img.planes[0]);
    out.v_offset = static_cast<size_t>(img.planes[2] - img.planes[0]);
    return out;
}

void i420_to_argb(const uint8_t* src_y, int stride_y, const uint8_t* src_u, int stride_u,
                  const uint8_t* src_v, int stride_v, uint8_t* dst_argb, int dst_stride, int width,
                  int height) {
#ifdef SCRAP_HAVE_LIBYUV
    libyuv::I420ToARGB(src_y, stride_y, src_u, stride_u, src_v, stride_v, dst_argb, dst_stride,
                       width, height);
#else
    for (int y = 0; y < height; ++y) {
        const uint8_t* y_row = src_y + y * stride_y;
        const uint8_t* u_row = src_u + (y >> 1) * stride_u;
        const uint8_t* v_row = src_v + (y >> 1) * stride_v;
        uint8_t* dst_row = dst_argb + y * dst_stride;
        for (int x = 0; x < width; ++x) {
            const int Y = static_cast<int>(y_row[x]) - 16;
            const int U = static_cast<int>(u_row[x >> 1]) - 128;
            const int V = static_cast<int>(v_row[x >> 1]) - 128;
            const int C = 298 * Y + 128;
            const uint8_t r = clamp_u8((C + 409 * V) >> 8);
            const uint8_t g = clamp_u8((C - 100 * U - 208 * V) >> 8);
            const uint8_t b = clamp_u8((C + 516 * U) >> 8);
            // libyuv ARGB byte order (BGRA in memory on little-endian).
            dst_row[x * 4 + 0] = b;
            dst_row[x * 4 + 1] = g;
            dst_row[x * 4 + 2] = r;
            dst_row[x * 4 + 3] = 255;
        }
    }
#endif
}

void i420_to_raw(const uint8_t* src_y, int stride_y, const uint8_t* src_u, int stride_u,
                 const uint8_t* src_v, int stride_v, uint8_t* dst_raw, int dst_stride, int width,
                 int height) {
#ifdef SCRAP_HAVE_LIBYUV
    libyuv::I420ToRAW(src_y, stride_y, src_u, stride_u, src_v, stride_v, dst_raw, dst_stride, width,
                      height);
#else
    for (int y = 0; y < height; ++y) {
        const uint8_t* y_row = src_y + y * stride_y;
        const uint8_t* u_row = src_u + (y >> 1) * stride_u;
        const uint8_t* v_row = src_v + (y >> 1) * stride_v;
        uint8_t* dst_row = dst_raw + y * dst_stride;
        for (int x = 0; x < width; ++x) {
            const int Y = static_cast<int>(y_row[x]) - 16;
            const int U = static_cast<int>(u_row[x >> 1]) - 128;
            const int V = static_cast<int>(v_row[x >> 1]) - 128;
            const int C = 298 * Y + 128;
            dst_row[x * 3 + 0] = clamp_u8((C + 409 * V) >> 8);
            dst_row[x * 3 + 1] = clamp_u8((C - 100 * U - 208 * V) >> 8);
            dst_row[x * 3 + 2] = clamp_u8((C + 516 * U) >> 8);
        }
    }
#endif
}

void i420_to_rgb(size_t width, size_t height, const uint8_t* src, std::vector<uint8_t>& dst) {
    const auto layout = get_vpx_i420_stride(width, height, kStrideAlign);
    dst.assign(width * height * 3, 0);
    i420_to_raw(src, static_cast<int>(layout.stride_y), src + layout.u_offset,
                static_cast<int>(layout.stride_uv), src + layout.v_offset,
                static_cast<int>(layout.stride_uv), dst.data(), static_cast<int>(width * 3),
                static_cast<int>(width), static_cast<int>(height));
}

void bgra_to_i420(size_t width, size_t height, const uint8_t* src, size_t src_len,
                  std::vector<uint8_t>& dst) {
    if (width == 0 || height == 0) {
        dst.clear();
        return;
    }
    const auto layout = get_vpx_i420_stride(width, height, kStrideAlign);
    const size_t total = std::max(layout.h * layout.stride_y * 12 / 8,
                                  layout.v_offset + ((layout.h + 1) >> 1) * layout.stride_uv);
    dst.assign(total, 0);
    const int src_stride = static_cast<int>(src_len / height);
    uint8_t* dst_y = dst.data();
    uint8_t* dst_u = dst.data() + layout.u_offset;
    uint8_t* dst_v = dst.data() + layout.v_offset;

#ifdef SCRAP_HAVE_LIBYUV
    libyuv::ARGBToI420(src, src_stride, dst_y, static_cast<int>(layout.stride_y), dst_u,
                       static_cast<int>(layout.stride_uv), dst_v,
                       static_cast<int>(layout.stride_uv), static_cast<int>(width),
                       static_cast<int>(height));
#else
    for (size_t y = 0; y < height; ++y) {
        const uint8_t* row = src + y * static_cast<size_t>(src_stride);
        uint8_t* y_out = dst_y + y * layout.stride_y;
        for (size_t x = 0; x < width; ++x) {
            const int b = row[x * 4 + 0];
            const int g = row[x * 4 + 1];
            const int r = row[x * 4 + 2];
            y_out[x] = clamp_u8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
        }
    }
    for (size_t y = 0; y < height; y += 2) {
        const uint8_t* row0 = src + y * static_cast<size_t>(src_stride);
        const uint8_t* row1 =
            src + std::min(y + 1, height - 1) * static_cast<size_t>(src_stride);
        uint8_t* u_out = dst_u + (y >> 1) * layout.stride_uv;
        uint8_t* v_out = dst_v + (y >> 1) * layout.stride_uv;
        for (size_t x = 0; x < width; x += 2) {
            const size_t x1 = std::min(x + 1, width - 1);
            const int b = (row0[x * 4 + 0] + row0[x1 * 4 + 0] + row1[x * 4 + 0] +
                           row1[x1 * 4 + 0] + 2) >>
                          2;
            const int g = (row0[x * 4 + 1] + row0[x1 * 4 + 1] + row1[x * 4 + 1] +
                           row1[x1 * 4 + 1] + 2) >>
                          2;
            const int r = (row0[x * 4 + 2] + row0[x1 * 4 + 2] + row1[x * 4 + 2] +
                           row1[x1 * 4 + 2] + 2) >>
                          2;
            u_out[x >> 1] = clamp_u8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
            v_out[x >> 1] = clamp_u8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        }
    }
#endif
}

void bgra_to_i420(size_t width, size_t height, const std::vector<uint8_t>& src,
                  std::vector<uint8_t>& dst) {
    bgra_to_i420(width, height, src.data(), src.size(), dst);
}

void nv12_to_i420(const uint8_t* src_y, int stride_y, const uint8_t* src_uv, int stride_uv,
                  size_t width, size_t height, std::vector<uint8_t>& dst) {
    if (width == 0 || height == 0) {
        dst.clear();
        return;
    }
    const auto layout = get_vpx_i420_stride(width, height, kStrideAlign);
    const size_t total = std::max(layout.h * layout.stride_y * 12 / 8,
                                  layout.v_offset + ((layout.h + 1) >> 1) * layout.stride_uv);
    dst.assign(total, 0);
    uint8_t* dst_y = dst.data();
    uint8_t* dst_u = dst.data() + layout.u_offset;
    uint8_t* dst_v = dst.data() + layout.v_offset;

#ifdef SCRAP_HAVE_LIBYUV
    libyuv::NV12ToI420(src_y, stride_y, src_uv, stride_uv, dst_y,
                       static_cast<int>(layout.stride_y), dst_u,
                       static_cast<int>(layout.stride_uv), dst_v,
                       static_cast<int>(layout.stride_uv), static_cast<int>(width),
                       static_cast<int>(height));
#else
    for (size_t y = 0; y < height; ++y) {
        std::memcpy(dst_y + y * layout.stride_y, src_y + y * static_cast<size_t>(stride_y), width);
    }
    const size_t half_h = (height + 1) >> 1;
    const size_t half_w = (width + 1) >> 1;
    for (size_t y = 0; y < half_h; ++y) {
        const uint8_t* uv_row = src_uv + y * static_cast<size_t>(stride_uv);
        uint8_t* u_row = dst_u + y * layout.stride_uv;
        uint8_t* v_row = dst_v + y * layout.stride_uv;
        for (size_t x = 0; x < half_w; ++x) {
            u_row[x] = uv_row[x * 2 + 0];
            v_row[x] = uv_row[x * 2 + 1];
        }
    }
#endif
}

void argb_mirror(const uint8_t* src_argb, int src_stride, uint8_t* dst_argb, int dst_stride,
                 int width, int height) {
#ifdef SCRAP_HAVE_LIBYUV
    libyuv::ARGBMirror(src_argb, src_stride, dst_argb, dst_stride, width, height);
#else
    for (int y = 0; y < height; ++y) {
        const uint8_t* s = src_argb + y * src_stride;
        uint8_t* d = dst_argb + y * dst_stride;
        for (int x = 0; x < width; ++x) {
            std::memcpy(d + (width - 1 - x) * 4, s + x * 4, 4);
        }
    }
#endif
}

void argb_rotate(const uint8_t* src_argb, int src_stride, uint8_t* dst_argb, int dst_stride,
                 int width, int height, int mode) {
#ifdef SCRAP_HAVE_LIBYUV
    libyuv::ARGBRotate(src_argb, src_stride, dst_argb, dst_stride, width, height,
                       static_cast<libyuv::RotationMode>(mode));
#else
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint8_t* px = src_argb + y * src_stride + x * 4;
            int dx = x;
            int dy = y;
            if (mode == 90) {
                dx = height - 1 - y;
                dy = x;
            } else if (mode == 180) {
                dx = width - 1 - x;
                dy = height - 1 - y;
            } else if (mode == 270) {
                dx = y;
                dy = width - 1 - x;
            }
            std::memcpy(dst_argb + dy * dst_stride + dx * 4, px, 4);
        }
    }
#endif
}

}  // namespace scrap
