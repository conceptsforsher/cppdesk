// cli.cpp — implementation of src/cli.rs (see cli.hpp).
#include <rustdesk/cli.hpp>

#include <rustdesk/common.hpp>
#include <rustdesk/port_forward.hpp>

#include <hbb_common/config.hpp>

#include <climits>
#include <cstdio>
#include <iostream>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace rustdesk::cli {
namespace {

bool parse_i32_strict(const std::string& s, int32_t& out) {
    if (s.empty()) {
        return false;
    }
    try {
        size_t pos = 0;
        const long long v = std::stoll(s, &pos, 10);
        if (pos != s.size() || v < INT32_MIN || v > INT32_MAX) {
            return false;
        }
        out = static_cast<int32_t>(v);
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace

std::string read_password_from_tty(const std::string& prompt) {
    if (!prompt.empty()) {
        std::fputs(prompt.c_str(), stderr);
        std::fflush(stderr);
    }

    std::string password;
#if defined(_WIN32)
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD old_mode = 0;
    bool have_mode = (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &old_mode) != 0);
    if (have_mode) {
        SetConsoleMode(h, old_mode & ~ENABLE_ECHO_INPUT);
    }
    std::getline(std::cin, password);
    if (have_mode) {
        SetConsoleMode(h, old_mode);
        std::fputc('\n', stderr);
        std::fflush(stderr);
    }
#else
    int fd = ::open("/dev/tty", O_RDWR);
    FILE* stream = nullptr;
    bool close_stream = false;
    if (fd >= 0) {
        stream = ::fdopen(fd, "r");
        if (stream) {
            close_stream = true;
        } else {
            ::close(fd);
            fd = -1;
        }
    }
    if (!stream) {
        stream = stdin;
        fd = ::fileno(stdin);
    }

    struct termios oldt {};
    const bool is_tty = (fd >= 0 && ::isatty(fd) && ::tcgetattr(fd, &oldt) == 0);
    if (is_tty) {
        struct termios newt = oldt;
        newt.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        ::tcsetattr(fd, TCSANOW, &newt);
    }

    int ch = 0;
    while ((ch = std::fgetc(stream)) != EOF && ch != '\n') {
        if (ch != '\r') {
            password.push_back(static_cast<char>(ch));
        }
    }

    if (is_tty) {
        ::tcsetattr(fd, TCSANOW, &oldt);
        std::fputc('\n', stderr);
        std::fflush(stderr);
    }
    if (close_stream) {
        std::fclose(stream);
    }
#endif
    return password;
}

std::optional<PortForwardOptions> parse_port_forward_arg(const std::string& spec,
                                                         std::string* error_out) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        const size_t pos = spec.find(':', start);
        if (pos == std::string::npos) {
            parts.push_back(spec.substr(start));
            break;
        }
        parts.push_back(spec.substr(start, pos - start));
        start = pos + 1;
    }

    if (parts.size() < 3) {
        if (error_out) {
            *error_out = "Wrong port-forward options";
        }
        return std::nullopt;
    }
    PortForwardOptions opt;
    opt.remote_id = parts[0];
    if (!parse_i32_strict(parts[1], opt.local_port)) {
        if (error_out) {
            *error_out = "Wrong local-port";
        }
        return std::nullopt;
    }
    if (!parse_i32_strict(parts[2], opt.remote_port)) {
        if (error_out) {
            *error_out = "Wrong remote-port";
        }
        return std::nullopt;
    }
    if (parts.size() > 3) {
        opt.remote_host = parts[3];
    }
    return opt;
}

Session::Session(std::string id, hbb_common::mpsc::UnboundedSender<Data> sender,
                 std::string password, PasswordPrompt prompt_fn)
    : id_(std::move(id)),
      lc_(std::make_shared<LoginShared>()),
      sender_(std::move(sender)),
      password_(std::move(password)),
      prompt_fn_(std::move(prompt_fn)) {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    lc_->handler.initialize(id_, false, true);
}

std::shared_ptr<Session> Session::create(const std::string& id,
                                         hbb_common::mpsc::UnboundedSender<Data> sender,
                                         PasswordPrompt prompt_fn) {
    if (!prompt_fn) {
        prompt_fn = read_password_from_tty;
    }
    std::string password;
    if (hbb_common::peer_load(id).password.empty()) {
        password = prompt_fn("Enter password: ");
    }
    return std::shared_ptr<Session>(
        new Session(id, std::move(sender), std::move(password), std::move(prompt_fn)));
}

void Session::msgbox(const std::string& msgtype, const std::string& title,
                     const std::string& text) {
    if (msgtype == "input-password") {
        sender_.send(DataLogin{password_, true});
    } else if (msgtype == "re-input-password") {
        std::fprintf(stderr, "%s: %s\n", title.c_str(), text.c_str());
        std::string pass = prompt_fn_("Enter password: ");
        sender_.send(DataLogin{std::move(pass), true});
    } else if (msgtype.find("error") != std::string::npos) {
        std::fprintf(stderr, "%s: %s: %s\n", msgtype.c_str(), title.c_str(), text.c_str());
    } else {
        std::fprintf(stderr, "%s: %s: %s\n", msgtype.c_str(), title.c_str(), text.c_str());
    }
}

bool Session::handle_login_error(const std::string& err) {
    std::lock_guard<std::mutex> lock(lc_->mutex);
    return lc_->handler.handle_login_error(err, *this);
}

void Session::handle_peer_info(const hbb::PeerInfo& pi) {
    std::string username;
    {
        std::lock_guard<std::mutex> lock(lc_->mutex);
        username = lc_->handler.get_username(pi);
    }
    std::lock_guard<std::mutex> lock(lc_->mutex);
    lc_->handler.handle_peer_info(username, pi);
}

void Session::handle_hash(const hbb::Hash& hash, hbb_common::TcpFramedStream& peer) {
    rustdesk::handle_hash(lc_, hash, *this, peer);
}

void Session::handle_login_from_ui(const std::string& password, bool remember,
                                   hbb_common::TcpFramedStream& peer) {
    rustdesk::handle_login_from_ui(lc_, password, remember, peer);
}

void Session::handle_test_delay(const hbb::TestDelay& t, hbb_common::TcpFramedStream& peer) {
    rustdesk::handle_test_delay(t, peer);
}

void start_one_port_forward(const std::string& id, int32_t port, const std::string& remote_host,
                            int32_t remote_port) {
    test_rendezvous_server();
    test_nat_type();
    auto [sender, receiver] = hbb_common::mpsc::unbounded_channel<Data>();
    auto handler = Session::create(id, sender);
    {
        std::lock_guard<std::mutex> lock(handler->login_config()->mutex);
        handler->login_config()->handler.port_forward = {remote_host, remote_port};
    }
    try {
        port_forward::listen(handler->id(), port, handler, receiver);
    } catch (const std::exception& err) {
        std::fprintf(stderr, "Failed to listen on %d: %s\n", port, err.what());
    }
}

}  // namespace rustdesk::cli
