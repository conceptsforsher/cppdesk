// SPDX-License-Identifier: AGPL-3.0-only
// terminal_service.hpp — C++20 translation of modern src/server/terminal_service.rs
// and src/server/terminal_helper.rs (rustdesk@8cf2266, v1.5.5).
// Implements real POSIX openpty() interactive remote shell sessions, window
// resizing (TIOCSWINSZ), persistent reconnectable session scrollback buffers,
// and protobuf TerminalAction / TerminalResponse translation.
#pragma once

#include <message.pb.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::server {

struct TerminalSessionInfo {
    int32_t terminal_id = 0;
    std::string service_id;
    std::string shell;
    uint16_t rows = 24;
    uint16_t cols = 80;
    int32_t child_pid = -1;
    bool persistent = false;
    bool running = false;
};

using TerminalOutputCallback =
    std::function<void(int32_t terminal_id, const std::vector<uint8_t>& data, bool exited, int32_t exit_code)>;

class TerminalService {
public:
    TerminalService();
    ~TerminalService();

    TerminalService(const TerminalService&) = delete;
    TerminalService& operator=(const TerminalService&) = delete;

    // Opens a real POSIX PTY child shell (`shell` defaults to $SHELL or /bin/sh).
    // Returns true on success and populates `err_out` on failure.
    bool open_session(int32_t terminal_id, uint16_t rows, uint16_t cols,
                      const std::string& shell, const std::string& service_id,
                      bool persistent, TerminalOutputCallback on_output,
                      std::string& err_out);

    // Reattaches to an existing persistent session and replays buffered scrollback.
    bool attach_session(int32_t terminal_id, TerminalOutputCallback on_output,
                        std::vector<uint8_t>& out_scrollback);

    // Writes raw keyboard/stdin bytes to the PTY master fd.
    bool write_input(int32_t terminal_id, const uint8_t* data, size_t len);
    bool write_input(int32_t terminal_id, const std::string& text) {
        return write_input(terminal_id, reinterpret_cast<const uint8_t*>(text.data()), text.size());
    }

    // Resizes the PTY via ioctl(TIOCSWINSZ).
    bool resize(int32_t terminal_id, uint16_t rows, uint16_t cols);

    // Terminates the child shell cleanly (SIGHUP -> wait -> SIGKILL fallback).
    bool close_session(int32_t terminal_id);

    // Detaches non-destructive persistent sessions or closes non-persistent sessions.
    void on_connection_closed();

    void close_all();

    std::vector<TerminalSessionInfo> list_sessions() const;
    std::optional<TerminalSessionInfo> session_info(int32_t terminal_id) const;

    // Dispatches a protobuf TerminalAction and returns an immediate TerminalResponse if applicable.
    std::optional<hbb::TerminalResponse> handle_action(const hbb::TerminalAction& action,
                                                       TerminalOutputCallback on_output);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rustdesk::server
