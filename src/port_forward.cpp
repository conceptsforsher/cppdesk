// port_forward.cpp — implementation of src/port_forward.rs (see port_forward.hpp).
#include <rustdesk/port_forward.hpp>

#include <rustdesk/process.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/util.hpp>

#include <poll.h>

#include <cerrno>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "message.pb.h"

namespace rustdesk::port_forward {
namespace {

using Clock = std::chrono::steady_clock;

// Connect to the remote peer and exchange login messages until PeerInfo is received.
// Any bytes arriving from the local forward client during the handshake
// are buffered and sent immediately after stream.set_raw().
std::optional<hbb_common::TcpFramedStream> connect_and_login(
    const std::string& id, hbb_common::mpsc::UnboundedReceiver<Data>& ui_receiver,
    Interface& interface, hbb_common::TcpFramedStream& forward, const Connector& connector) {
    hbb_common::TcpFramedStream stream = connector(id);
    std::vector<uint8_t> buffer;

    auto deadline = Clock::now() + std::chrono::milliseconds(hbb_common::kConnectTimeoutMs);

    while (true) {
        // First drain already available data from channels and socket buffers.
        ui_receiver.clear_wake();
        while (auto d = ui_receiver.try_recv()) {
            if (auto* login = std::get_if<DataLogin>(&*d)) {
                interface.handle_login_from_ui(login->password, login->remember, stream);
            }
        }

        // Check incoming raw bytes from the local client.
        while (auto bytes = forward.try_next()) {
            buffer.insert(buffer.end(), bytes->begin(), bytes->end());
        }
        if (forward.peer_closed()) {
            return std::nullopt;
        }

        // Check incoming protobuf frames from the remote peer.
        bool logged_in = false;
        while (auto bytes = stream.try_next()) {
            deadline = Clock::now() + std::chrono::milliseconds(hbb_common::kConnectTimeoutMs);
            hbb::Message msg_in;
            if (!msg_in.ParseFromArray(bytes->data(), static_cast<int>(bytes->size()))) {
                throw std::runtime_error("Failed to parse protobuf Message");
            }
            switch (msg_in.union_case()) {
                case hbb::Message::kHash:
                    interface.handle_hash(msg_in.hash(), stream);
                    break;
                case hbb::Message::kLoginResponse: {
                    const auto& lr = msg_in.login_response();
                    if (lr.union_case() == hbb::LoginResponse::kError) {
                        interface.handle_login_error(lr.error());
                        return std::nullopt;
                    }
                    if (lr.union_case() == hbb::LoginResponse::kPeerInfo) {
                        interface.handle_peer_info(lr.peer_info());
                        logged_in = true;
                    }
                    break;
                }
                case hbb::Message::kTestDelay:
                    interface.handle_test_delay(msg_in.test_delay(), stream);
                    break;
                default:
                    break;
            }
            if (logged_in) {
                break;
            }
        }
        if (logged_in) {
            break;
        }
        if (stream.peer_closed()) {
            throw std::runtime_error("Reset by the peer");
        }

        const auto now = Clock::now();
        if (now >= deadline) {
            throw std::runtime_error("Timeout");
        }
        const int wait_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());

        struct pollfd fds[3]{
            {stream.fd(), POLLIN, 0},
            {ui_receiver.wake_fd(), POLLIN, 0},
            {forward.fd(), POLLIN, 0},
        };
        const int rc = ::poll(fds, 3, wait_ms > 0 ? wait_ms : 1);
        if (rc < 0 && errno != EINTR) {
            throw std::runtime_error("poll failed in port_forward::connect_and_login");
        }
    }

    stream.set_raw();
    if (!buffer.empty()) {
        stream.send_bytes(buffer);
    }
    return stream;
}

}  // namespace

void run_rdp(uint16_t port) {
    try {
        process::spawn("mstsc", {"/v:localhost:" + std::to_string(port)});
    } catch (...) {
        // upstream: .spawn().ok()
    }
}

void run_forward(hbb_common::TcpFramedStream forward, hbb_common::TcpFramedStream stream) {
    forward.set_raw();
    stream.set_raw();

    while (true) {
        // First drain any bytes already buffered in rbuf_ after the mode switch.
        while (auto bytes = forward.try_next()) {
            if (!bytes->empty()) {
                stream.send_bytes(*bytes);
            }
        }
        if (forward.peer_closed()) {
            break;
        }

        while (auto bytes = stream.try_next()) {
            if (!bytes->empty()) {
                forward.send_bytes(*bytes);
            }
        }
        if (stream.peer_closed()) {
            break;
        }

        struct pollfd fds[2]{
            {forward.fd(), POLLIN, 0},
            {stream.fd(), POLLIN, 0},
        };
        const int rc = ::poll(fds, 2, -1);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            while (auto bytes = forward.try_next()) {
                if (!bytes->empty()) {
                    stream.send_bytes(*bytes);
                }
            }
            if (forward.peer_closed()) {
                break;
            }
        }
        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            while (auto bytes = stream.try_next()) {
                if (!bytes->empty()) {
                    forward.send_bytes(*bytes);
                }
            }
            if (stream.peer_closed()) {
                break;
            }
        }
    }
}

void listen_with_connector(const std::string& id, int32_t port,
                           std::shared_ptr<Interface> interface,
                           hbb_common::mpsc::UnboundedReceiver<Data>& ui_receiver,
                           Connector connector, std::function<void(uint16_t)> on_listening,
                           std::function<void(uint16_t)> on_rdp) {
    const auto bind_addr = hbb_common::to_socket_addr("0.0.0.0:" + std::to_string(port));
    auto listener = hbb_common::TcpListener::bind(bind_addr, true);
    if (!listener) {
        throw std::runtime_error("Failed to bind port forward listener on port " +
                                 std::to_string(port));
    }
    const auto local = listener->local_addr();
    const uint16_t actual_port = local ? local->port : static_cast<uint16_t>(port);
    if (on_listening) {
        on_listening(actual_port);
    }

    auto trigger_rdp = [&](uint16_t p) {
        if (on_rdp) {
            on_rdp(p);
        } else {
            run_rdp(p);
        }
    };

    const bool is_rdp = (port == 0);
    if (is_rdp) {
        trigger_rdp(actual_port);
    }

    while (true) {
        ui_receiver.clear_wake();
        bool should_close = false;
        while (auto d = ui_receiver.try_recv()) {
            if (std::holds_alternative<DataClose>(*d)) {
                should_close = true;
                break;
            }
            if (std::holds_alternative<DataNewRdp>(*d)) {
                trigger_rdp(actual_port);
            }
        }
        if (should_close || ui_receiver.closed()) {
            break;
        }

        struct pollfd fds[2]{
            {listener->fd(), POLLIN, 0},
            {ui_receiver.wake_fd(), POLLIN, 0},
        };
        const int rc = ::poll(fds, 2, -1);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            ui_receiver.clear_wake();
            while (auto d = ui_receiver.try_recv()) {
                if (std::holds_alternative<DataClose>(*d)) {
                    should_close = true;
                    break;
                }
                if (std::holds_alternative<DataNewRdp>(*d)) {
                    trigger_rdp(actual_port);
                }
            }
            if (should_close) {
                break;
            }
        }

        if (fds[0].revents & POLLIN) {
            auto accepted = listener->accept(100);
            if (!accepted) {
                continue;
            }
            accepted->set_raw();
            try {
                auto stream =
                    connect_and_login(id, ui_receiver, *interface, *accepted, connector);
                if (stream) {
                    auto iface = interface;
                    std::thread([fwd = std::move(*accepted), peer = std::move(*stream),
                                 iface = std::move(iface)]() mutable {
                        try {
                            run_forward(std::move(fwd), std::move(peer));
                        } catch (const std::exception& err) {
                            iface->msgbox("error", "Error", err.what());
                        }
                    }).detach();
                }
            } catch (const std::exception& err) {
                interface->msgbox("error", "Error", err.what());
            }
        }
    }
}

void listen(const std::string& id, int32_t port, std::shared_ptr<Interface> interface,
            hbb_common::mpsc::UnboundedReceiver<Data>& ui_receiver) {
    listen_with_connector(
        id, port, std::move(interface), ui_receiver,
        [](const std::string& peer_id) { return Client::start(peer_id).stream; });
}

}  // namespace rustdesk::port_forward
