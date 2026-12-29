// SPDX-License-Identifier: AGPL-3.0-only
#include <hbb_common/compress.hpp>

#include <zstd.h>

#include <algorithm>
#include <cstring>

namespace hbb_common {
namespace {

constexpr int kCompressLevel = 3;  // config::COMPRESS_LEVEL

}  // namespace

std::vector<uint8_t> compress(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) return {};
    const size_t bound = ZSTD_compressBound(len);
    std::vector<uint8_t> out(bound);
    const size_t written = ZSTD_compress(out.data(), out.size(), data, len, kCompressLevel);
    if (ZSTD_isError(written)) return {};
    out.resize(written);
    return out;
}

bool decompress_with_limit(const uint8_t* data, size_t len, size_t limit,
                           std::vector<uint8_t>& out) {
    out.clear();
    if (data == nullptr || len == 0) return false;
    ZSTD_DStream* ds = ZSTD_createDStream();
    if (ds == nullptr) return false;
    const size_t init = ZSTD_initDStream(ds);
    if (ZSTD_isError(init)) {
        ZSTD_freeDStream(ds);
        return false;
    }
    ZSTD_inBuffer in{data, len, 0};
    std::vector<uint8_t> chunk(64 * 1024);
    bool ok = true;
    while (in.pos < in.size) {
        ZSTD_outBuffer ob{chunk.data(), chunk.size(), 0};
        const size_t ret = ZSTD_decompressStream(ds, &ob, &in);
        if (ZSTD_isError(ret)) {
            ok = false;
            break;
        }
        out.insert(out.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(ob.pos));
        if (out.size() > limit) {
            ok = false;
            break;
        }
        if (ret == 0 && in.pos == in.size) break;
    }
    ZSTD_freeDStream(ds);
    if (!ok) out.clear();
    return ok;
}

std::vector<uint8_t> decompress(const uint8_t* data, size_t len) {
    std::vector<uint8_t> out;
    if (!decompress_with_limit(data, len, kMaxDecompressedSize, out)) return {};
    return out;
}

}  // namespace hbb_common
