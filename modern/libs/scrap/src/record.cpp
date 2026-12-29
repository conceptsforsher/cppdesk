// SPDX-License-Identifier: AGPL-3.0-only
// record.cpp — WebM/EBML video recorder (translation of libs/scrap/src/common/record.rs).
#include <scrap/modern_codecs.hpp>

#include <chrono>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace scrap {

namespace {

void write_be(std::vector<uint8_t>& out, uint64_t val, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) {
        out.push_back(static_cast<uint8_t>((val >> (i * 8)) & 0xFF));
    }
}

void write_vint_size(std::vector<uint8_t>& out, uint64_t size) {
    if (size < 0x7F) {
        out.push_back(static_cast<uint8_t>(0x80 | size));
    } else if (size < 0x3FFF) {
        out.push_back(static_cast<uint8_t>(0x40 | (size >> 8)));
        out.push_back(static_cast<uint8_t>(size & 0xFF));
    } else if (size < 0x1FFFFF) {
        out.push_back(static_cast<uint8_t>(0x20 | (size >> 16)));
        out.push_back(static_cast<uint8_t>((size >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(size & 0xFF));
    } else {
        out.push_back(static_cast<uint8_t>(0x10 | (size >> 24)));
        out.push_back(static_cast<uint8_t>((size >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((size >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(size & 0xFF));
    }
}

void write_id(std::vector<uint8_t>& out, uint32_t id) {
    if (id <= 0xFF) write_be(out, id, 1);
    else if (id <= 0xFFFF) write_be(out, id, 2);
    else if (id <= 0xFFFFFF) write_be(out, id, 3);
    else write_be(out, id, 4);
}

void write_elem_uint(std::vector<uint8_t>& out, uint32_t id, uint64_t val) {
    write_id(out, id);
    int len = 1;
    if (val > 0xFFFFFF) len = 4;
    else if (val > 0xFFFF) len = 3;
    else if (val > 0xFF) len = 2;
    write_vint_size(out, static_cast<uint64_t>(len));
    write_be(out, val, len);
}

void write_elem_str(std::vector<uint8_t>& out, uint32_t id, const std::string& s) {
    write_id(out, id);
    write_vint_size(out, s.size());
    out.insert(out.end(), s.begin(), s.end());
}

void write_elem_bytes(std::vector<uint8_t>& out, uint32_t id, const std::vector<uint8_t>& body) {
    write_id(out, id);
    write_vint_size(out, body.size());
    out.insert(out.end(), body.begin(), body.end());
}

std::string webm_codec_id(CodecFormat fmt) {
    switch (fmt) {
        case CodecFormat::VP8: return "V_VP8";
        case CodecFormat::VP9: return "V_VP9";
        case CodecFormat::AV1: return "V_AV1";
        case CodecFormat::H264: return "V_MPEG4/ISO/AVC";
        case CodecFormat::H265: return "V_MPEGH/ISO/HEVC";
    }
    return "V_VP9";
}

}  // namespace

std::string sanitize_filename_component(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        if (c < 0x20 || c == 0x7F || c == '<' || c == '>' || c == ':' || c == '"' ||
            c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::filesystem::path WebmRecorder::build_recording_path(const RecorderContext& ctx, CodecFormat fmt) {
    std::filesystem::path dir(ctx.dir);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto now = std::chrono::system_clock::now();
    const auto t = std::chrono::system_clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::tm tm_buf{};
    localtime_r(&t, &tm_buf);
    std::string fmt_lower = codec_format_name(fmt);
    for (char& c : fmt_lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const char* ext = (fmt == CodecFormat::VP8 || fmt == CodecFormat::VP9 || fmt == CodecFormat::AV1)
                          ? ".webm"
                          : ".mp4";
    std::ostringstream oss;
    oss << (ctx.server ? "incoming_" : "outgoing_")
        << sanitize_filename_component(ctx.id) << "_"
        << std::put_time(&tm_buf, "%Y%m%d%H%M%S")
        << std::setw(3) << std::setfill('0') << ms << "_"
        << (ctx.camera ? "camera" : "display") << ctx.display_idx << "_"
        << fmt_lower << ext;
    return dir / oss.str();
}

struct WebmRecorder::Impl {
    std::ofstream file;
    std::function<void(const RecordState&)> on_state;
    bool finalized = false;
    bool has_cluster = false;
    uint64_t cluster_start_ms = 0;
    std::vector<uint8_t> cluster_buf;

    void flush_cluster() {
        if (!has_cluster || cluster_buf.empty()) return;
        std::vector<uint8_t> cluster;
        write_elem_uint(cluster, 0xE7, cluster_start_ms);  // Timecode
        cluster.insert(cluster.end(), cluster_buf.begin(), cluster_buf.end());
        std::vector<uint8_t> wrapped;
        write_elem_bytes(wrapped, 0x1F43B675, cluster);  // Cluster ID
        file.write(reinterpret_cast<const char*>(wrapped.data()),
                   static_cast<std::streamsize>(wrapped.size()));
        file.flush();
        cluster_buf.clear();
        has_cluster = false;
    }
};

WebmRecorder::WebmRecorder(const std::filesystem::path& filepath,
                           uint32_t width,
                           uint32_t height,
                           CodecFormat codec,
                           std::function<void(const RecordState&)> on_state)
    : impl_(std::make_unique<Impl>()), path_(filepath) {
    impl_->on_state = std::move(on_state);
    std::error_code ec;
    if (!filepath.parent_path().empty()) {
        std::filesystem::create_directories(filepath.parent_path(), ec);
    }
    impl_->file.open(filepath, std::ios::binary | std::ios::trunc);
    if (!impl_->file) {
        throw std::runtime_error("Failed to open recording file: " + filepath.string());
    }

    // 1. EBML Header (0x1A45DFA3)
    std::vector<uint8_t> ebml_body;
    write_elem_uint(ebml_body, 0x4286, 1);         // EBMLVersion
    write_elem_uint(ebml_body, 0x42F7, 1);         // EBMLReadVersion
    write_elem_uint(ebml_body, 0x42F2, 4);         // EBMLMaxIDLength
    write_elem_uint(ebml_body, 0x42F3, 8);         // EBMLMaxSizeLength
    write_elem_str(ebml_body, 0x4282, "webm");     // DocType
    write_elem_uint(ebml_body, 0x4287, 4);         // DocTypeVersion
    write_elem_uint(ebml_body, 0x4285, 2);         // DocTypeReadVersion

    std::vector<uint8_t> hdr;
    write_elem_bytes(hdr, 0x1A45DFA3, ebml_body);

    // 2. Segment (0x18538067) with unknown streaming size (0x01FFFFFFFFFFFFFF)
    write_id(hdr, 0x18538067);
    const uint8_t unknown_sz[8] = {0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    hdr.insert(hdr.end(), unknown_sz, unknown_sz + 8);

    // 3. Segment Info (0x1549A966): TimecodeScale = 1,000,000 ns (1 ms)
    std::vector<uint8_t> info;
    write_elem_uint(info, 0x2AD7B1, 1000000);
    write_elem_str(info, 0x4D80, "cppdesk-modern");
    write_elem_str(info, 0x5741, "cppdesk-modern");
    write_elem_bytes(hdr, 0x1549A966, info);

    // 4. Tracks (0x1654AE6B) -> TrackEntry (0xAE) -> Video (0xE0)
    std::vector<uint8_t> video;
    write_elem_uint(video, 0xB0, width);   // PixelWidth
    write_elem_uint(video, 0xBA, height);  // PixelHeight

    std::vector<uint8_t> track_entry;
    write_elem_uint(track_entry, 0xD7, 1);  // TrackNumber
    write_elem_uint(track_entry, 0x73C5, 1);  // TrackUID
    write_elem_uint(track_entry, 0x83, 1);  // TrackType = video
    write_elem_str(track_entry, 0x86, webm_codec_id(codec));
    write_elem_bytes(track_entry, 0xE0, video);

    std::vector<uint8_t> tracks;
    write_elem_bytes(tracks, 0xAE, track_entry);
    write_elem_bytes(hdr, 0x1654AE6B, tracks);

    impl_->file.write(reinterpret_cast<const char*>(hdr.data()),
                      static_cast<std::streamsize>(hdr.size()));
    impl_->file.flush();
    if (impl_->on_state) impl_->on_state({RecordStateKind::NewFile, filepath.string()});
}

WebmRecorder::~WebmRecorder() {
    try {
        finalize();
    } catch (...) {
    }
}

bool WebmRecorder::write_video_frame(const uint8_t* data, size_t len,
                                     uint64_t timestamp_ms, bool keyframe) {
    if (!impl_ || impl_->finalized || !impl_->file) return false;
    if (!impl_->has_cluster || keyframe || timestamp_ms < impl_->cluster_start_ms ||
        (timestamp_ms - impl_->cluster_start_ms) > 30000) {
        impl_->flush_cluster();
        impl_->has_cluster = true;
        impl_->cluster_start_ms = timestamp_ms;
    }
    const int16_t rel_ts = static_cast<int16_t>(timestamp_ms - impl_->cluster_start_ms);
    // SimpleBlock (0xA3): track_vint(0x81) + rel_ts(be16) + flags(0x80 if keyframe) + frame data
    std::vector<uint8_t> block;
    block.reserve(4 + len);
    block.push_back(0x81);
    block.push_back(static_cast<uint8_t>((rel_ts >> 8) & 0xFF));
    block.push_back(static_cast<uint8_t>(rel_ts & 0xFF));
    block.push_back(keyframe ? 0x80 : 0x00);
    block.insert(block.end(), data, data + len);

    write_elem_bytes(impl_->cluster_buf, 0xA3, block);
    ++frames_written_;
    if (impl_->on_state) impl_->on_state({RecordStateKind::NewFrame, path_.string()});
    return true;
}

void WebmRecorder::finalize() {
    if (!impl_ || impl_->finalized) return;
    impl_->flush_cluster();
    impl_->file.close();
    impl_->finalized = true;
    if (impl_->on_state) impl_->on_state({RecordStateKind::WriteTail, path_.string()});
}

}  // namespace scrap
