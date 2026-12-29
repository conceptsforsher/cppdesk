// SPDX-License-Identifier: AGPL-3.0-only
// clipboard_file_service.cpp — C++20 implementation of bidirectional MS-RDPECLIP
// Cliprdr protobuf <-> ClipboardFile bridge and server-side file serving.
#include <rustdesk/server/clipboard_file_service.hpp>

#include <cstring>

namespace rustdesk::server {

std::optional<clipboard::ClipboardFile> proto_to_cliprdr(const hbb::Cliprdr& proto) {
    using namespace clipboard;
    switch (proto.union_case()) {
        case hbb::Cliprdr::kReady:
            return ClipboardFile{ClipboardFileMonitorReady{}};
        case hbb::Cliprdr::kFormatList: {
            ClipboardFileFormatList fl;
            for (int i = 0; i < proto.format_list().formats_size(); ++i) {
                const auto& f = proto.format_list().formats(i);
                fl.format_list.emplace_back(f.id(), f.format());
            }
            return ClipboardFile{std::move(fl)};
        }
        case hbb::Cliprdr::kFormatListResponse:
            return ClipboardFile{
                ClipboardFileFormatListResponse{proto.format_list_response().msg_flags()}};
        case hbb::Cliprdr::kFormatDataRequest:
            return ClipboardFile{ClipboardFileFormatDataRequest{
                proto.format_data_request().requested_format_id()}};
        case hbb::Cliprdr::kFormatDataResponse: {
            const auto& r = proto.format_data_response();
            return ClipboardFile{ClipboardFileFormatDataResponse{
                r.msg_flags(),
                std::vector<uint8_t>(r.format_data().begin(), r.format_data().end())}};
        }
        case hbb::Cliprdr::kFileContentsRequest: {
            const auto& r = proto.file_contents_request();
            ClipboardFileContentsRequest out;
            out.stream_id = r.stream_id();
            out.list_index = r.list_index();
            out.dw_flags = r.dw_flags();
            out.n_position_low = r.n_position_low();
            out.n_position_high = r.n_position_high();
            out.cb_requested = r.cb_requested();
            out.have_clip_data_id = r.have_clip_data_id();
            out.clip_data_id = r.clip_data_id();
            return ClipboardFile{out};
        }
        case hbb::Cliprdr::kFileContentsResponse: {
            const auto& r = proto.file_contents_response();
            return ClipboardFile{ClipboardFileContentsResponse{
                r.msg_flags(), r.stream_id(),
                std::vector<uint8_t>(r.requested_data().begin(), r.requested_data().end())}};
        }
        case hbb::Cliprdr::kTryEmpty:
            return ClipboardFile{ClipboardFileTryEmpty{}};
        case hbb::Cliprdr::kFiles: {
            ClipboardFileFiles ff;
            for (int i = 0; i < proto.files().files_size(); ++i) {
                const auto& f = proto.files().files(i);
                ff.files.emplace_back(f.name(), f.size());
            }
            return ClipboardFile{std::move(ff)};
        }
        default:
            return std::nullopt;
    }
}

std::optional<hbb::Cliprdr> cliprdr_to_proto(const clipboard::ClipboardFile& cf) {
    using namespace clipboard;
    hbb::Cliprdr out;
    if (std::holds_alternative<ClipboardFileMonitorReady>(cf.payload)) {
        out.mutable_ready();
        return out;
    }
    if (const auto* fl = std::get_if<ClipboardFileFormatList>(&cf.payload)) {
        auto* p = out.mutable_format_list();
        for (const auto& [id, name] : fl->format_list) {
            auto* f = p->add_formats();
            f->set_id(id);
            f->set_format(name);
        }
        return out;
    }
    if (const auto* r = std::get_if<ClipboardFileFormatListResponse>(&cf.payload)) {
        out.mutable_format_list_response()->set_msg_flags(r->msg_flags);
        return out;
    }
    if (const auto* r = std::get_if<ClipboardFileFormatDataRequest>(&cf.payload)) {
        out.mutable_format_data_request()->set_requested_format_id(r->requested_format_id);
        return out;
    }
    if (const auto* r = std::get_if<ClipboardFileFormatDataResponse>(&cf.payload)) {
        auto* p = out.mutable_format_data_response();
        p->set_msg_flags(r->msg_flags);
        p->set_format_data(r->format_data.data(), r->format_data.size());
        return out;
    }
    if (const auto* r = std::get_if<ClipboardFileContentsRequest>(&cf.payload)) {
        auto* p = out.mutable_file_contents_request();
        p->set_stream_id(r->stream_id);
        p->set_list_index(r->list_index);
        p->set_dw_flags(r->dw_flags);
        p->set_n_position_low(r->n_position_low);
        p->set_n_position_high(r->n_position_high);
        p->set_cb_requested(r->cb_requested);
        p->set_have_clip_data_id(r->have_clip_data_id);
        p->set_clip_data_id(r->clip_data_id);
        return out;
    }
    if (const auto* r = std::get_if<ClipboardFileContentsResponse>(&cf.payload)) {
        auto* p = out.mutable_file_contents_response();
        p->set_msg_flags(r->msg_flags);
        p->set_stream_id(r->stream_id);
        p->set_requested_data(r->requested_data.data(), r->requested_data.size());
        return out;
    }
    if (std::holds_alternative<ClipboardFileTryEmpty>(cf.payload)) {
        out.mutable_try_empty();
        return out;
    }
    if (const auto* ff = std::get_if<ClipboardFileFiles>(&cf.payload)) {
        auto* p = out.mutable_files();
        for (const auto& [name, sz] : ff->files) {
            auto* f = p->add_files();
            f->set_name(name);
            f->set_size(sz);
        }
        return out;
    }
    return std::nullopt;
}

ClipboardFileBridge::ClipboardFileBridge(SendProtoFn sender) : sender_(std::move(sender)) {}

void ClipboardFileBridge::set_sender(SendProtoFn sender) {
    std::lock_guard<std::mutex> lk(mu_);
    sender_ = std::move(sender);
}

bool ClipboardFileBridge::has_sender() const {
    std::lock_guard<std::mutex> lk(mu_);
    return static_cast<bool>(sender_);
}

bool ClipboardFileBridge::publish_local_files(int32_t conn_id,
                                              const std::vector<std::filesystem::path>& paths) {
    std::vector<std::string> str_paths;
    for (const auto& p : paths) {
        std::error_code ec;
        if (!std::filesystem::exists(p, ec)) continue;
        str_paths.push_back(p.string());
    }
    if (str_paths.empty()) return false;

    SendProtoFn send_fn;
    {
        std::lock_guard<std::mutex> lk(mu_);
        files_server_.sync_files(str_paths);
        auto [lid, pdu] = files_server_.get_file_list_pdu(conn_id);
        if (pdu.empty()) return false;
        last_list_id_ = lid;
        last_fdesc_pdu_ = std::move(pdu);
        send_fn = sender_;
    }

    hbb::Message msg;
    auto* fl = msg.mutable_cliprdr()->mutable_format_list();
    auto* fmt = fl->add_formats();
    fmt->set_id(0xC0BC);
    fmt->set_format("FileGroupDescriptorW");
    return send_fn ? send_fn(conn_id, msg) : true;
}

std::vector<hbb::Cliprdr> ClipboardFileBridge::handle_incoming(int32_t conn_id,
                                                               const hbb::Cliprdr& msg) {
    std::vector<hbb::Cliprdr> replies;
    SendProtoFn send_fn;
    {
        std::lock_guard<std::mutex> lk(mu_);
        send_fn = sender_;

        switch (msg.union_case()) {
            case hbb::Cliprdr::kFormatList: {
                hbb::Cliprdr ack;
                ack.mutable_format_list_response()->set_msg_flags(clipboard::kCbResponseOk);
                replies.push_back(std::move(ack));
                break;
            }
            case hbb::Cliprdr::kFormatDataRequest: {
                hbb::Cliprdr resp;
                auto* fdr = resp.mutable_format_data_response();
                auto [lid, pdu] = files_server_.get_file_list_pdu(conn_id);
                if (!pdu.empty()) {
                    last_list_id_ = lid;
                    last_fdesc_pdu_ = pdu;
                }
                if (!last_fdesc_pdu_.empty()) {
                    fdr->set_msg_flags(clipboard::kCbResponseOk);
                    fdr->set_format_data(last_fdesc_pdu_.data(), last_fdesc_pdu_.size());
                } else {
                    fdr->set_msg_flags(clipboard::kCbResponseFail);
                }
                replies.push_back(std::move(resp));
                break;
            }
            case hbb::Cliprdr::kFileContentsRequest: {
                const auto& r = msg.file_contents_request();
                clipboard::ClipboardFileContentsRequest req;
                req.stream_id = r.stream_id();
                req.list_index = r.list_index();
                req.dw_flags = r.dw_flags();
                req.n_position_low = r.n_position_low();
                req.n_position_high = r.n_position_high();
                req.cb_requested = r.cb_requested();
                req.have_clip_data_id = r.have_clip_data_id();
                req.clip_data_id = r.have_clip_data_id() ? r.clip_data_id() : last_list_id_;

                try {
                    const auto cf_resp = files_server_.serve_file_contents(conn_id, req);
                    if (auto proto_resp = cliprdr_to_proto(cf_resp)) {
                        replies.push_back(std::move(*proto_resp));
                    } else {
                        hbb::Cliprdr fail;
                        fail.mutable_file_contents_response()->set_stream_id(r.stream_id());
                        fail.mutable_file_contents_response()->set_msg_flags(
                            clipboard::kCbResponseFail);
                        replies.push_back(std::move(fail));
                    }
                } catch (...) {
                    hbb::Cliprdr fail;
                    fail.mutable_file_contents_response()->set_stream_id(r.stream_id());
                    fail.mutable_file_contents_response()->set_msg_flags(
                        clipboard::kCbResponseFail);
                    replies.push_back(std::move(fail));
                }
                break;
            }
            default:
                break;
        }
    }

    if (send_fn) {
        for (const auto& r : replies) {
            hbb::Message m;
            *m.mutable_cliprdr() = r;
            (void)send_fn(conn_id, m);
        }
    }
    return replies;
}

hbb::Message ClipboardFileBridge::make_format_data_request(int32_t format_id) {
    hbb::Message m;
    m.mutable_cliprdr()->mutable_format_data_request()->set_requested_format_id(format_id);
    return m;
}

hbb::Message ClipboardFileBridge::make_file_size_request(int32_t stream_id, int32_t list_index,
                                                         int32_t clip_data_id) {
    hbb::Message m;
    auto* r = m.mutable_cliprdr()->mutable_file_contents_request();
    r->set_stream_id(stream_id);
    r->set_list_index(list_index);
    r->set_dw_flags(static_cast<int32_t>(clipboard::kFileContentsFlagSize));
    r->set_cb_requested(8);
    r->set_have_clip_data_id(true);
    r->set_clip_data_id(clip_data_id);
    return m;
}

hbb::Message ClipboardFileBridge::make_file_range_request(int32_t stream_id, int32_t list_index,
                                                          uint64_t offset, uint32_t length,
                                                          int32_t clip_data_id) {
    hbb::Message m;
    auto* r = m.mutable_cliprdr()->mutable_file_contents_request();
    r->set_stream_id(stream_id);
    r->set_list_index(list_index);
    r->set_dw_flags(static_cast<int32_t>(clipboard::kFileContentsFlagRange));
    r->set_n_position_low(static_cast<int32_t>(offset & 0xFFFFFFFFu));
    r->set_n_position_high(static_cast<int32_t>((offset >> 32) & 0xFFFFFFFFu));
    r->set_cb_requested(static_cast<int32_t>(length));
    r->set_have_clip_data_id(true);
    r->set_clip_data_id(clip_data_id);
    return m;
}

void ClipboardFileBridge::on_connection_closed(int32_t /*conn_id*/) {
    std::lock_guard<std::mutex> lk(mu_);
    files_server_.clear();
    last_fdesc_pdu_.clear();
    last_list_id_ = 0;
}

}  // namespace rustdesk::server
