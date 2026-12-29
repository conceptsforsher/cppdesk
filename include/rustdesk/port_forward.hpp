// port_forward.hpp — translation of src/port_forward.rs (step 16, part 13 d1013487).
//
// Local TCP port-forwarding listener (and RDP mode when port == 0):
// accepts incoming local connections, opens a session to the remote
// host via Client::start (or a test Connector), performs login via
// client::Interface, switches both streams to raw mode, and forwards
// data bidirectionally.

#pragma once

#include <rustdesk/client.hpp>

#include <hbb_common/mpsc.hpp>
#include <hbb_common/tcp.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace rustdesk::port_forward {

using Connector = std::function<hbb_common::TcpFramedStream(const std::string& id)>;

// Launch mstsc /v:localhost:<port> (upstream run_rdp).
void run_rdp(uint16_t port);

// Main entry point (upstream port_forward::listen).
// Listens on 0.0.0.0:<port>, handles DataClose and DataNewRdp from ui_receiver,
// and runs connect_and_login + run_forward for each incoming connection.
void listen(const std::string& id, int32_t port, std::shared_ptr<Interface> interface,
            hbb_common::mpsc::UnboundedReceiver<Data>& ui_receiver);

// Extended version with a pluggable connector and hooks for hermetic tests
// (by default listen() delegates here with Client::start and run_rdp).
void listen_with_connector(const std::string& id, int32_t port,
                           std::shared_ptr<Interface> interface,
                           hbb_common::mpsc::UnboundedReceiver<Data>& ui_receiver,
                           Connector connector,
                           std::function<void(uint16_t)> on_listening = nullptr,
                           std::function<void(uint16_t)> on_rdp = nullptr);

// Bidirectional forwarding of raw bytes between local and remote sockets
// until either side closes (upstream run_forward).
void run_forward(hbb_common::TcpFramedStream forward, hbb_common::TcpFramedStream stream);

}  // namespace rustdesk::port_forward
