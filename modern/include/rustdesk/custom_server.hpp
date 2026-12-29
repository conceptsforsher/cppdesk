// SPDX-License-Identifier: AGPL-3.0-only
// custom_server.hpp — translation of modern src/custom_server.rs.
#pragma once

#include <stdexcept>
#include <string>

namespace rustdesk {

struct CustomServer {
    std::string key;
    std::string host;
    std::string api;
    std::string relay;

    bool operator==(const CustomServer&) const = default;
};

// Parses "host=...,key=...,api=...,relay=..." filenames and the
// "rustdesk-licensed-<base64(json)>" form (JSON is accepted unsigned, or
// signed with the embedded public key). Throws std::runtime_error on failure.
CustomServer get_custom_server_from_string(const std::string& s);

}  // namespace rustdesk
