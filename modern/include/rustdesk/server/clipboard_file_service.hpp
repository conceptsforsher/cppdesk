// SPDX-License-Identifier: AGPL-3.0-only
// clipboard_file_service.hpp — C++20 bidirectional MS-RDPECLIP Cliprdr bridge
// between protobuf hbb::Cliprdr messages and clipboard::ClipboardFile /
// UnixCliprdrServiceContext (modern src/clipboard_file.rs + server/clipboard_service.rs).
#pragma once

#include <clipboard/clipboard.hpp>
#include <message.pb.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::server {

// Lossless bidirectional wire conversion: protobuf hbb::Cliprdr <-> clipboard::ClipboardFile.
std::optional<clipboard::ClipboardFile> proto_to_cliprdr(const hbb::Cliprdr& proto);
std::optional<hbb::Cliprdr> cliprdr_to_proto(const clipboard::ClipboardFile& cf);

// End-to-end file copy-paste coordinator for one or more peer connections.
// Serves local files over MS-RDPECLIP FileContentsRequest (SIZE + RANGE) and
// assembles remotely copied files into a local staging directory.
class ClipboardFileBridge {
public:
    using SendProtoFn = std::function<bool(int32_t conn_id, const hbb::Message& msg)>;

    explicit ClipboardFileBridge(SendProtoFn sender = nullptr);

    void set_sender(SendProtoFn sender);
    bool has_sender() const;

    // Announces local `paths` as copied files on `conn_id` (emits CliprdrServerFormatList).
    bool publish_local_files(int32_t conn_id, const std::vector<std::filesystem::path>& paths);

    // Processes an incoming protobuf hbb::Cliprdr PDU from `conn_id` and automatically
    // emits any protocol reply (FormatListResponse, FormatDataResponse with 592-byte
    // FILEDESCRIPTORW PDU, or FileContentsResponse SIZE/RANGE chunks) via `sender`.
    std::vector<hbb::Cliprdr> handle_incoming(int32_t conn_id, const hbb::Cliprdr& msg);

    // Requests format data (file descriptor list) or file contents from remote peer.
    static hbb::Message make_format_data_request(int32_t format_id = 0xC0BC);
    static hbb::Message make_file_size_request(int32_t stream_id, int32_t list_index,
                                               int32_t clip_data_id);
    static hbb::Message make_file_range_request(int32_t stream_id, int32_t list_index,
                                                uint64_t offset, uint32_t length,
                                                int32_t clip_data_id);

    // Removes per-connection state on disconnect.
    void on_connection_closed(int32_t conn_id);

    clipboard::ClipFilesServer& files_server() { return files_server_; }

private:
    mutable std::mutex mu_;
    SendProtoFn sender_;
    clipboard::ClipFilesServer files_server_;
    int32_t last_list_id_ = 0;
    std::vector<uint8_t> last_fdesc_pdu_;
};

}  // namespace rustdesk::server
