// SPDX-License-Identifier: AGPL-3.0-only
// mcp_stdio.hpp — C++20 translation of modern src/flutter_mcp.rs (rustdesk@8cf2266, v1.5.5).
// Implements a Model Context Protocol (MCP) JSON-RPC 2.0 server over stdio
// (Content-Length or newline-delimited JSON-RPC) exposing RustDesk tools.
#pragma once

#include <hbb_common/json.hpp>

#include <functional>
#include <istream>
#include <ostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::mcp {

struct ToolSpec {
    std::string name;
    std::string description;
    std::vector<std::pair<std::string, std::string>> params;  // name -> type ("string","boolean","integer")
};

struct ToolResult {
    bool is_error = false;
    std::string text;
};

using ToolHandler = std::function<ToolResult(const hbb_common::json::Object& arguments)>;

class McpServer {
public:
    explicit McpServer(std::string server_name = "rustdesk-mcp",
                       std::string server_version = "1.5.5");

    // Registers built-in RustDesk tools (get_status, list_peers, get_option, set_option,
    // list_lan_peers, get_privacy_status, parse_port_forward).
    void register_default_tools();

    void register_tool(ToolSpec spec, ToolHandler handler);

    // Processes a single JSON-RPC 2.0 request string and returns the JSON-RPC 2.0 response
    // (empty string for notifications without an id).
    std::string handle_request(const std::string& request_json);

    // Runs a newline-delimited JSON-RPC 2.0 loop over `in` -> `out` until EOF.
    size_t serve_stdio(std::istream& in, std::ostream& out);

    size_t tool_count() const { return tools_.size(); }

private:
    std::string server_name_;
    std::string server_version_;
    std::vector<ToolSpec> specs_;
    std::unordered_map<std::string, ToolHandler> tools_;
};

}  // namespace rustdesk::mcp
