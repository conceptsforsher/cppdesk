// SPDX-License-Identifier: AGPL-3.0-only
// update_metadata.cpp — translation of modern src/update_metadata.rs, artifact.rs, offline.rs, and manual_update.rs.
#include <rustdesk/update_metadata.hpp>

#include <hbb_common/json.hpp>

#include <sodium.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace rustdesk::update_metadata {

namespace {

struct UpdateArtifact {
    std::string platform;
    std::string arch;
    std::string format;
    std::string url;
    std::string file_name;
    uint64_t size = 0;
    std::string sha256;
};

struct UpdateMetadata {
    uint32_t schema_version = 0;
    std::string app;
    std::string package_id;
    std::string version;
    std::string release_id;
    std::string published_at;
    std::string signature_key_id;
    std::vector<UpdateArtifact> artifacts;
};

struct UpdateSignature {
    uint32_t schema_version = 0;
    std::string algorithm;
    std::string key_id;
    std::string signature;
};

void ensure_sodium() {
    static const bool ok = (sodium_init() >= 0);
    if (!ok) throw std::runtime_error("failed to initialize libsodium");
}

bool is_sha256_hex(const std::string& v) {
    if (v.size() != 64) return false;
    return std::all_of(v.begin(), v.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

std::array<uint8_t, 64> decode_ed25519_signature(const std::string& encoded) {
    ensure_sodium();
    std::vector<uint8_t> decoded(encoded.size());
    size_t bin_len = 0;
    if (sodium_base642bin(decoded.data(), decoded.size(), encoded.c_str(), encoded.size(),
                          nullptr, &bin_len, nullptr, sodium_base64_VARIANT_ORIGINAL) != 0 ||
        bin_len != 64) {
        throw std::runtime_error("invalid update signature base64 or length");
    }
    decoded.resize(bin_len);
    // Strict canonical base64 check matching upstream `STANDARD.encode(&decoded) == encoded`.
    const size_t b64_max = sodium_base64_ENCODED_LEN(bin_len, sodium_base64_VARIANT_ORIGINAL);
    std::string reencoded(b64_max, '\0');
    sodium_bin2base64(reencoded.data(), reencoded.size(), decoded.data(), decoded.size(),
                      sodium_base64_VARIANT_ORIGINAL);
    reencoded.resize(std::strlen(reencoded.c_str()));
    if (reencoded != encoded) {
        throw std::runtime_error("invalid update signature length or encoding");
    }
    std::array<uint8_t, 64> sig{};
    std::memcpy(sig.data(), decoded.data(), 64);
    return sig;
}

const hbb_common::json::Value* find_field(const hbb_common::json::Object& obj, const std::string& key) {
    for (const auto& m : obj) {
        if (m.key == key) return &m.value;
    }
    return nullptr;
}

std::string require_str(const hbb_common::json::Object& obj, const std::string& key, const char* ctx) {
    const auto* v = find_field(obj, key);
    if (!v || !v->as_string()) {
        throw std::runtime_error(std::string(ctx) + ": missing string field '" + key + "'");
    }
    return *v->as_string();
}

uint64_t require_u64(const hbb_common::json::Object& obj, const std::string& key, const char* ctx) {
    const auto* v = find_field(obj, key);
    if (!v || !v->as_u64()) {
        throw std::runtime_error(std::string(ctx) + ": missing uint field '" + key + "'");
    }
    return *v->as_u64();
}

UpdateSignature parse_signature_json(const std::vector<uint8_t>& bytes) {
    const std::string s(bytes.begin(), bytes.end());
    const auto val = hbb_common::json::parse(s);
    const auto* obj = val.as_object();
    if (!obj) throw std::runtime_error("invalid update signature JSON");
    UpdateSignature sig;
    sig.schema_version = static_cast<uint32_t>(require_u64(*obj, "schema_version", "signature"));
    sig.algorithm = require_str(*obj, "algorithm", "signature");
    sig.key_id = require_str(*obj, "key_id", "signature");
    sig.signature = require_str(*obj, "signature", "signature");
    return sig;
}

UpdateMetadata parse_metadata_json(const std::vector<uint8_t>& bytes) {
    const std::string s(bytes.begin(), bytes.end());
    const auto val = hbb_common::json::parse(s);
    const auto* obj = val.as_object();
    if (!obj) throw std::runtime_error("invalid update metadata JSON");
    UpdateMetadata md;
    md.schema_version = static_cast<uint32_t>(require_u64(*obj, "schema_version", "metadata"));
    md.app = require_str(*obj, "app", "metadata");
    md.package_id = require_str(*obj, "package_id", "metadata");
    md.version = require_str(*obj, "version", "metadata");
    md.release_id = require_str(*obj, "release_id", "metadata");
    md.published_at = require_str(*obj, "published_at", "metadata");
    md.signature_key_id = require_str(*obj, "signature_key_id", "metadata");
    const auto* arts = find_field(*obj, "artifacts");
    if (!arts || !arts->as_array()) throw std::runtime_error("metadata: missing artifacts array");
    for (const auto& item : *arts->as_array()) {
        const auto* ao = item.as_object();
        if (!ao) throw std::runtime_error("metadata: invalid artifact object");
        UpdateArtifact a;
        a.platform = require_str(*ao, "platform", "artifact");
        a.arch = require_str(*ao, "arch", "artifact");
        a.format = require_str(*ao, "format", "artifact");
        a.url = require_str(*ao, "url", "artifact");
        a.file_name = require_str(*ao, "file_name", "artifact");
        a.size = require_u64(*ao, "size", "artifact");
        a.sha256 = require_str(*ao, "sha256", "artifact");
        md.artifacts.push_back(std::move(a));
    }
    return md;
}

void validate_artifact(const UpdateArtifact& artifact, const ArtifactUrlPolicy& policy) {
    validate_artifact_file_name(artifact.file_name);
    if (!is_sha256_hex(artifact.sha256)) {
        throw std::runtime_error("invalid update artifact sha256");
    }
    if (artifact.url.find('?') != std::string::npos || artifact.url.find('#') != std::string::npos) {
        throw std::runtime_error("update artifact URL must not contain query or fragment");
    }
    const size_t scheme_pos = artifact.url.find("://");
    if (scheme_pos == std::string::npos) {
        throw std::runtime_error("invalid update artifact URL");
    }
    const std::string scheme = artifact.url.substr(0, scheme_pos);
    const size_t auth_start = scheme_pos + 3;
    const size_t path_start = artifact.url.find('/', auth_start);
    if (path_start == std::string::npos) {
        throw std::runtime_error("update artifact URL has no path");
    }
    const std::string authority = artifact.url.substr(auth_start, path_start - auth_start);
    if (policy.kind == ArtifactUrlPolicyKind::ExactPrefix) {
        const std::string expected_url = policy.exact_prefix + artifact.file_name;
        if (artifact.url != expected_url) {
            throw std::runtime_error("update artifact URL is outside expected release prefix");
        }
    } else {
        if (scheme != "https" || authority.empty() || authority.find('@') != std::string::npos) {
            throw std::runtime_error("signed update artifact URL must be an HTTPS URL without credentials");
        }
    }
    const size_t last_slash = artifact.url.rfind('/');
    const std::string basename = (last_slash == std::string::npos) ? "" : artifact.url.substr(last_slash + 1);
    if (basename != artifact.file_name) {
        throw std::runtime_error("update artifact URL basename mismatch");
    }
}

}  // namespace

std::span<const TrustedUpdateKey> default_trusted_update_keys() {
    static const std::array<TrustedUpdateKey, 1> kKeys = {{
        TrustedUpdateKey{
            "2026-ed25519-main",
            kSignatureAlgorithm,
            {52, 214, 32, 65, 191, 134, 137, 75, 157, 74, 67, 221, 150, 161, 118, 215,
             218, 35, 236, 156, 127, 120, 133, 156, 197, 141, 37, 22, 47, 106, 181, 177},
        },
    }};
    return kKeys;
}

void validate_artifact_file_name(const std::string& file_name) {
    if (file_name.empty() || file_name == "." || file_name == "..") {
        throw std::runtime_error("invalid update artifact file name");
    }
    for (unsigned char c : file_name) {
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == '-')) {
            throw std::runtime_error("invalid update artifact file name");
        }
    }
}

std::string release_id_from_update_url(const std::string& update_url) {
    constexpr std::string_view kPrefix = "https://github.com/rustdesk/rustdesk/releases/tag/";
    if (!update_url.starts_with(kPrefix)) {
        throw std::runtime_error("unsupported update release URL");
    }
    std::string tag = update_url.substr(kPrefix.size());
    while (!tag.empty() && tag.back() == '/') tag.pop_back();
    if (tag.empty() || tag.find('/') != std::string::npos ||
        tag.find('?') != std::string::npos || tag.find('#') != std::string::npos) {
        throw std::runtime_error("invalid release id in update URL");
    }
    return tag;
}

std::string display_version_from_release_id(const std::string& release_id) {
    if (release_id.empty()) throw std::runtime_error("empty release id");
    std::string v = release_id;
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
    if (v.empty()) throw std::runtime_error("invalid release id");
    return v;
}

VerifiedUpdateArtifact verify_update_metadata_with_keys(
    const std::vector<uint8_t>& metadata_bytes,
    const std::vector<uint8_t>& signature_bytes,
    const UpdateMetadataRequirements& requirements,
    const std::string& expected_package_id,
    const ArtifactUrlPolicy& url_policy,
    std::span<const TrustedUpdateKey> trusted_keys) {
    const auto update_sig = parse_signature_json(signature_bytes);
    if (update_sig.schema_version != kSignatureSchemaVersion) {
        throw std::runtime_error("unsupported update signature schema version");
    }
    if (update_sig.algorithm != kSignatureAlgorithm) {
        throw std::runtime_error("unsupported update signature algorithm");
    }
    const auto sig_bytes = decode_ed25519_signature(update_sig.signature);
    const TrustedUpdateKey* key = nullptr;
    for (const auto& k : trusted_keys) {
        if (k.key_id == update_sig.key_id && k.algorithm == update_sig.algorithm) {
            key = &k;
            break;
        }
    }
    if (!key) throw std::runtime_error("unsupported update signature key");

    ensure_sodium();
    std::vector<uint8_t> signed_bytes;
    const size_t ctx_len = std::strlen(kUpdateMetadataSignatureContext);
    signed_bytes.reserve(ctx_len + metadata_bytes.size());
    signed_bytes.insert(signed_bytes.end(),
                        reinterpret_cast<const uint8_t*>(kUpdateMetadataSignatureContext),
                        reinterpret_cast<const uint8_t*>(kUpdateMetadataSignatureContext) + ctx_len);
    signed_bytes.insert(signed_bytes.end(), metadata_bytes.begin(), metadata_bytes.end());
    if (crypto_sign_verify_detached(sig_bytes.data(), signed_bytes.data(), signed_bytes.size(),
                                    key->public_key.data()) != 0) {
        throw std::runtime_error("invalid update metadata signature");
    }

    const auto md = parse_metadata_json(metadata_bytes);
    if (md.schema_version != kMetadataSchemaVersion) {
        throw std::runtime_error("unsupported update metadata schema version");
    }
    if (md.signature_key_id != update_sig.key_id) {
        throw std::runtime_error("update metadata signature key id mismatch");
    }
    if (md.app != kUpdateApp) {
        throw std::runtime_error("update metadata app mismatch");
    }
    if (md.package_id != expected_package_id) {
        throw std::runtime_error("update metadata package id is not allowed");
    }
    if (md.version != requirements.expected_version) {
        throw std::runtime_error("update metadata version mismatch");
    }
    if (md.release_id != requirements.expected_release_id) {
        throw std::runtime_error("update metadata release id mismatch");
    }
    for (const auto& a : md.artifacts) {
        validate_artifact_file_name(a.file_name);
    }

    const UpdateArtifact* selected = nullptr;
    for (const auto& a : md.artifacts) {
        if (a.platform == requirements.artifact.platform &&
            a.arch == requirements.artifact.arch &&
            a.format == requirements.artifact.format) {
            if (selected != nullptr) {
                throw std::runtime_error("multiple matching update artifacts found");
            }
            selected = &a;
        }
    }
    if (!selected) throw std::runtime_error("matching update artifact not found");
    validate_artifact(*selected, url_policy);

    return VerifiedUpdateArtifact{
        md.version,
        selected->url,
        selected->file_name,
        selected->size,
        selected->sha256,
    };
}

VerifiedUpdateArtifact verify_update_metadata(const std::vector<uint8_t>& metadata_bytes,
                                              const std::vector<uint8_t>& signature_bytes,
                                              const UpdateMetadataRequirements& requirements) {
    ArtifactUrlPolicy policy;
    policy.kind = ArtifactUrlPolicyKind::ExactPrefix;
    policy.exact_prefix = requirements.expected_artifact_url_prefix;
    return verify_update_metadata_with_keys(
        metadata_bytes, signature_bytes, requirements, kPublicUpdatePackageId, policy,
        default_trusted_update_keys());
}

VerifiedUpdateArtifact verify_offline_update_metadata(
    const std::vector<uint8_t>& metadata_bytes,
    const std::vector<uint8_t>& signature_bytes,
    const OfflineUpdateMetadataRequirements& requirements,
    std::span<const TrustedUpdateKey> trusted_keys) {
    const std::string s(metadata_bytes.begin(), metadata_bytes.end());
    const auto val = hbb_common::json::parse(s);
    const auto* obj = val.as_object();
    if (!obj) throw std::runtime_error("invalid update metadata JSON");
    const std::string version = require_str(*obj, "version", "offline metadata");
    const std::string release_id = require_str(*obj, "release_id", "offline metadata");
    const std::string expected_version = display_version_from_release_id(release_id);
    if (version != expected_version) {
        throw std::runtime_error("offline update metadata version and release id mismatch");
    }

    UpdateMetadataRequirements req;
    req.expected_version = expected_version;
    req.expected_release_id = release_id;
    req.artifact = requirements.artifact;
    ArtifactUrlPolicy policy;
    policy.kind = ArtifactUrlPolicyKind::SignedHttps;

    auto keys = trusted_keys.empty() ? default_trusted_update_keys() : trusted_keys;
    auto art = verify_update_metadata_with_keys(
        metadata_bytes, signature_bytes, req, requirements.expected_package_id, policy, keys);
    if (art.file_name != requirements.local_file_name) {
        throw std::runtime_error("local update file name does not match signed metadata");
    }
    return art;
}

MacosUpdateArguments parse_macos_update_args(const std::vector<std::string>& args) {
    if (args.size() == 1 && args[0] == "--update") {
        return MacosUpdateArguments{MacosUpdateArgKind::CurrentApp, {}, {}, {}};
    }
    if (args.size() == 2 && args[0] == "--update" && args[1].ends_with(".dmg")) {
        return MacosUpdateArguments{MacosUpdateArgKind::LegacyDmg, args[1], {}, {}};
    }
    if (args.size() == 6 && args[0] == "--update" && args[1].ends_with(".dmg") &&
        args[2] == "--metadata" && args[4] == "--signature") {
        return MacosUpdateArguments{MacosUpdateArgKind::VerifiedDmg, args[1], args[3], args[5]};
    }
    throw std::runtime_error(
        "Usage: --update [update.dmg --metadata rustdesk-update.json --signature rustdesk-update.json.sig]");
}

std::string expected_update_package_id(bool is_custom_client,
                                       const std::optional<std::string>& bundle_id) {
    if (!bundle_id.has_value() || bundle_id->empty()) {
        throw std::runtime_error("client bundle identifier is missing");
    }
    if (!is_custom_client && *bundle_id == kPublicMacosBundleId) {
        return kPublicUpdatePackageId;
    }
    return *bundle_id;
}

std::vector<uint8_t> read_update_sidecar(const std::filesystem::path& path) {
    std::error_code ec;
    const auto st = std::filesystem::symlink_metadata(path, ec);
    if (ec) throw std::runtime_error("failed to inspect update sidecar: " + path.string());
    if (!std::filesystem::is_regular_file(st)) {
        throw std::runtime_error("update sidecar is not a regular file: " + path.string());
    }
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz > kUpdateSidecarMaxBytes) {
        throw std::runtime_error("update sidecar exceeds maximum size: " + path.string());
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("failed to open update sidecar: " + path.string());
    std::vector<uint8_t> out(sz);
    if (sz > 0) f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(sz));
    return out;
}

}  // namespace rustdesk::update_metadata
