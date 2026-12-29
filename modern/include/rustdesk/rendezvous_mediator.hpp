// SPDX-License-Identifier: AGPL-3.0-only
// rendezvous_mediator.hpp — C++20 translation of modern src/rendezvous_mediator.rs
// (rustdesk@8cf2266, v1.5.5): Rendezvous registration (RegisterPeer/RegisterPk),
// UDP/TCP/IPv6 hole punching, FetchLocalAddr, RequestRelay, WebRTC SDP/ICE
// signaling, OnlineRequest batching, TestNat, and Ed25519 signed IdPk / KxParams.
#pragma once

#include <hbb_common/config.hpp>
#include <hbb_common/lib.hpp>
#include <hbb_common/stream.hpp>
#include <hbb_common/transport_ext.hpp>
#include <hbb_common/udp.hpp>
#include <rendezvous.pb.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rustdesk::rendezvous {

// Encodes/decodes a ResolvedAddr using RustDesk's compact AddrMangle format
// (matching hbb_common::AddrMangle::encode / decode).
std::vector<uint8_t> mangle_addr(const hbb_common::ResolvedAddr& addr);
std::optional<hbb_common::ResolvedAddr> unmangle_addr(const std::string& bytes);
std::optional<hbb_common::ResolvedAddr> unmangle_addr(const uint8_t* data, size_t len);

// Signs `IdPk` (id, ephemeral pk, optional DTLS fingerprint, kx_version) with host Ed25519 sk,
// and verifies it against the expected host Ed25519 pk (libsodium crypto_sign).
std::vector<uint8_t> sign_id_pk(const hbb::IdPk& id_pk, const std::vector<uint8_t>& ed25519_sk);
std::optional<hbb::IdPk> verify_and_parse_id_pk(const std::vector<uint8_t>& signed_blob,
                                                const std::vector<uint8_t>& ed25519_pk);

// Signs & verifies `KxParams` prefixed with kKxParamsDomain ("rdkx-params") for Kx v1!
std::vector<uint8_t> sign_kx_params(const hbb::KxParams& params,
                                    const std::vector<uint8_t>& ed25519_sk);
std::optional<hbb::KxParams> verify_and_parse_kx_params(const std::vector<uint8_t>& signed_blob,
                                                        const std::vector<uint8_t>& ed25519_pk);

// Parses OnlineResponse bitfield into per-peer online booleans (MSB-first bit order).
std::vector<bool> decode_online_states(const std::string& states_bytes, size_t peer_count);
std::string encode_online_states(const std::vector<bool>& states);

// ControlPermissions bitmask helpers (rendezvous.proto ControlPermissions).
bool has_control_permission(const hbb::ControlPermissions& perms,
                            hbb::ControlPermissions::Permission bit);
void set_control_permission(hbb::ControlPermissions& perms,
                            hbb::ControlPermissions::Permission bit, bool enabled);
hbb::ControlPermissions all_control_permissions();

// Server-side RendezvousMediator: maintains UDP registration with hbbs, handles
// PunchHole / FetchLocalAddr / RequestRelay / WebRTC SDP+ICE / RegisterPk, and
// invokes callbacks when an incoming peer connection is ready.
struct MediatorConfig {
    std::string host;           // e.g., "127.0.0.1:21116"
    std::string id;
    std::string uuid;
    std::vector<uint8_t> ed25519_pk;
    int32_t serial = hbb_common::kSerial;
    uint64_t reg_interval_ms = 15'000;
    bool no_register_device = false;
};

struct MediatorStats {
    uint64_t register_peer_sent = 0;
    uint64_t register_pk_sent = 0;
    uint64_t punch_holes_handled = 0;
    uint64_t relays_handled = 0;
    uint64_t local_addr_handled = 0;
    uint64_t webrtc_offers_handled = 0;
    bool key_confirmed = false;
};

class RendezvousMediator {
public:
    using RelayRequestHandler = std::function<void(const hbb::RequestRelay& req)>;
    using PunchHoleHandler = std::function<std::optional<hbb::PunchHoleSent>(const hbb::PunchHole& ph)>;
    using FetchLocalAddrHandler =
        std::function<std::optional<hbb::LocalAddr>(const hbb::FetchLocalAddr& req)>;
    using IceCandidateHandler = std::function<void(const hbb::IceCandidate& cand)>;

    explicit RendezvousMediator(MediatorConfig cfg);
    ~RendezvousMediator();

    RendezvousMediator(const RendezvousMediator&) = delete;
    RendezvousMediator& operator=(const RendezvousMediator&) = delete;

    void set_relay_handler(RelayRequestHandler cb);
    void set_punch_hole_handler(PunchHoleHandler cb);
    void set_fetch_local_addr_handler(FetchLocalAddrHandler cb);
    void set_ice_candidate_handler(IceCandidateHandler cb);

    // Starts the background UDP rendezvous loop.
    bool start();
    void stop();
    bool is_running() const;

    // Manually processes a single RendezvousMessage (also used by unit tests & WS/TCP mode).
    std::optional<hbb::RendezvousMessage> handle_message(const hbb::RendezvousMessage& msg);

    // Sends a single RegisterPeer immediately.
    bool send_register_peer();

    // Sends a single RegisterPk immediately.
    bool send_register_pk();

    // Queries online status of `peer_ids` from `server_addr` over UDP.
    static std::vector<bool> query_online_peers(const std::string& server_addr,
                                                const std::string& my_id,
                                                const std::vector<std::string>& peer_ids,
                                                uint64_t timeout_ms = 3000);

    // Performs a TestNatRequest probe against `server_addr` over TCP.
    static std::optional<hbb::TestNatResponse> test_nat_type(const std::string& server_addr,
                                                             int32_t serial,
                                                             uint64_t timeout_ms = 3000);

    MediatorStats stats() const;
    std::optional<hbb_common::ResolvedAddr> local_udp_addr() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rustdesk::rendezvous
