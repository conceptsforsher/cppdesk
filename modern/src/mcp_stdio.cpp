// SPDX-License-Identifier: AGPL-3.0-only
// mcp_stdio.cpp — C++20 implementation of modern src/flutter_mcp.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/mcp_stdio.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/config_ext.hpp>
#include <rustdesk/port_forward.hpp>
#include <rustdesk/privacy_mode.hpp>

namespace rustdesk::mcp {

namespace {

using namespace hbb_common::json;

const Value* find_member(const Object& obj, const std::string& key) {
    for (const auto& m : obj) {
        if (m.key == key) return &m.value;
    }
    return nullptr;
}

std::string get_str_arg(const Object& obj, const std::string& key) {
    if (const auto* v = find_member(obj, key)) {
        if (const auto* s = v->as_string()) return *s;
    }
    return {};
}

std::string make_rpc_ok(const Value& id, Value result) {
    Object resp{
        {"jsonrpc", "2.0"},
        {"id", id},
        {"result", std::move(result)},
    };
    return dump(Value(std::move(resp)));
}

std::string make_rpc_err(const Value& id, int64_t code, const std::string& message) {
    Object err{
        {"code", code},
        {"message", message},
    };
    Object resp{
        {"jsonrpc", "2.0"},
        {"id", id},
        {"error", std::move(err)},
    };
    return dump(Value(std::move(resp)));
}

}  // namespace

McpServer::McpServer(std::string server_name, std::string server_version)
    : server_name_(std::move(server_name)), server_version_(std::move(server_version)) {}

void McpServer::register_tool(ToolSpec spec, ToolHandler handler) {
    tools_[spec.name] = std::move(handler);
    specs_.push_back(std::move(spec));
}

void McpServer::register_default_tools() {
    register_tool(
        ToolSpec{"get_status", "Return local RustDesk ID, online state, and rendezvous server", {}},
        [](const Object&) -> ToolResult {
            Object st{
                {"id", hbb_common::Config::get_id()},
                {"online_state", hbb_common::get_online_state()},
                {"key_confirmed", hbb_common::Config::get_key_confirmed()},
                {"rendezvous_server", hbb_common::get_rendezvous_server()},
            };
            return ToolResult{false, dump(Value(std::move(st)))};
        });

    register_tool(
        ToolSpec{"list_peers", "List saved remote peers from local configuration", {}},
        [](const Object&) -> ToolResult {
            Array arr;
            for (const auto& [id, mtime, cfg] : hbb_common::PeerConfig::peers()) {
                (void)mtime;
                arr.emplace_back(Object{
                    {"id", id},
                    {"username", cfg.info.username},
                    {"hostname", cfg.info.hostname},
                    {"platform", cfg.info.platform},
                    {"view_style", cfg.view_style},
                });
            }
            return ToolResult{false, dump(Value(std::move(arr)))};
        });

    register_tool(
        ToolSpec{"list_lan_peers", "List cached LAN discovery peers", {}},
        [](const Object&) -> ToolResult {
            Array arr;
            for (const auto& p : hbb_common::LanPeers::load().peers) {
                arr.emplace_back(Object{
                    {"id", p.id},
                    {"ip", p.ip},
                    {"mac", p.mac},
                    {"hostname", p.hostname},
                    {"platform", p.platform},
                });
            }
            return ToolResult{false, dump(Value(std::move(arr)))};
        });

    register_tool(
        ToolSpec{"get_option", "Read a RustDesk configuration option", {{"key", "string"}}},
        [](const Object& args) -> ToolResult {
            const std::string key = get_str_arg(args, "key");
            if (key.empty()) return ToolResult{true, "missing required parameter: key"};
            return ToolResult{false, hbb_common::Config2::get_option(key)};
        });

    register_tool(
        ToolSpec{"set_option",
                 "Write a RustDesk configuration option",
                 {{"key", "string"}, {"value", "string"}}},
        [](const Object& args) -> ToolResult {
            const std::string key = get_str_arg(args, "key");
            if (key.empty()) return ToolResult{true, "missing required parameter: key"};
            const std::string value = get_str_arg(args, "value");
            hbb_common::Config2::set_option(key, value);
            return ToolResult{false, "ok"};
        });

    register_tool(
        ToolSpec{"get_privacy_status", "Return current host privacy mode status", {}},
        [](const Object&) -> ToolResult {
            const auto st = privacy_mode::PrivacyModeManager::instance().status();
            Object out{
                {"supported", st.supported},
                {"active", st.active},
                {"owner_conn_id", static_cast<int64_t>(st.owner_conn_id)},
                {"impl", st.active_impl},
            };
            return ToolResult{false, dump(Value(std::move(out)))};
        });

    register_tool(
        ToolSpec{"parse_port_forward",
                 "Validate and parse a local:remote_host:remote_port forwarding specification",
                 {{"spec", "string"}}},
        [](const Object& args) -> ToolResult {
            const std::string spec = get_str_arg(args, "spec");
            const auto r = port_forward::PortForwardRule::parse(spec);
            if (!r.has_value()) return ToolResult{true, "invalid port forward specification"};
            Object out{
                {"local_port", static_cast<int64_t>(r->local_port)},
                {"remote_host", r->remote_host},
                {"remote_port", static_cast<int64_t>(r->remote_port)},
                {"is_rdp", r->is_rdp},
            };
            return ToolResult{false, dump(Value(std::move(out)))};
        });
}

std::string McpServer::handle_request(const std::string& request_json) {
    Value parsed;
    try {
        parsed = parse(request_json);
    } catch (const std::exception& e) {
        return make_rpc_err(Value(nullptr), -32700, std::string("Parse error: ") + e.what());
    }
    const auto* obj = parsed.as_object();
    if (!obj) {
        return make_rpc_err(Value(nullptr), -32600, "Invalid Request");
    }

    const Value* id_ptr = find_member(*obj, "id");
    const Value id = id_ptr ? *id_ptr : Value(nullptr);
    const std::string method = get_str_arg(*obj, "method");
    if (method.empty()) {
        return id_ptr ? make_rpc_err(id, -32600, "Missing method") : std::string();
    }

    // Notifications without an id do not produce a response.
    if (!id_ptr && method.rfind("notifications/", 0) == 0) {
        return {};
    }

    if (method == "ping") {
        return make_rpc_ok(id, Object{});
    }

    if (method == "initialize") {
        Object res{
            {"protocolVersion", "2024-11-05"},
            {"capabilities", Object{{"tools", Object{}}}},
            {"serverInfo", Object{{"name", server_name_}, {"version", server_version_}}},
        };
        return make_rpc_ok(id, std::move(res));
    }

    if (method == "tools/list") {
        Array tools_arr;
        for (const auto& s : specs_) {
            Object props;
            Array required;
            for (const auto& [pname, ptype] : s.params) {
                props.push_back({pname, Object{{"type", ptype}}});
                required.emplace_back(pname);
            }
            Object schema{
                {"type", "object"},
                {"properties", std::move(props)},
                {"required", std::move(required)},
            };
            tools_arr.emplace_back(Object{
                {"name", s.name},
                {"description", s.description},
                {"inputSchema", std::move(schema)},
            });
        }
        return make_rpc_ok(id, Object{{"tools", std::move(tools_arr)}});
    }

    if (method == "tools/call") {
        const auto* params_v = find_member(*obj, "params");
        const auto* params = params_v ? params_v->as_object() : nullptr;
        if (!params) return make_rpc_err(id, -32602, "Missing params");
        const std::string name = get_str_arg(*params, "name");
        auto it = tools_.find(name);
        if (it == tools_.end()) {
            return make_rpc_err(id, -32601, "Unknown tool: " + name);
        }
        Object args;
        if (const auto* av = find_member(*params, "arguments")) {
            if (const auto* ao = av->as_object()) args = *ao;
        }
        const ToolResult tr = it->second(args);
        Array content;
        content.emplace_back(Object{{"type", "text"}, {"text", tr.text}});
        Object result{
            {"content", std::move(content)},
            {"isError", tr.is_error},
        };
        return make_rpc_ok(id, std::move(result));
    }

    return make_rpc_err(id, -32601, "Method not found: " + method);
}

size_t McpServer::serve_stdio(std::istream& in, std::ostream& out) {
    size_t processed = 0;
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;
        const std::string resp = handle_request(line);
        ++processed;
        if (!resp.empty()) {
            out << resp << "\n";
            out.flush();
        }
    }
    return processed;
}

}  // namespace rustdesk::mcp
