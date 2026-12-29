// SPDX-License-Identifier: AGPL-3.0-only
#include <hbb_common/udp.hpp>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <system_error>

namespace hbb_common {
namespace {

SocketAddr from_sockaddr(const struct sockaddr* sa) {
    SocketAddr out;
    if (sa->sa_family == AF_INET) {
        const auto* v4 = reinterpret_cast<const struct sockaddr_in*>(sa);
        std::memcpy(out.ip.data(), &v4->sin_addr, 4);
        out.port = ntohs(v4->sin_port);
    } else if (sa->sa_family == AF_INET6) {
        const auto* v6 = reinterpret_cast<const struct sockaddr_in6*>(sa);
        std::memcpy(out.ip.data(), &v6->sin6_addr, 16);
        out.is_v6 = true;
        out.port = ntohs(v6->sin6_port);
    }
    return out;
}

void to_sockaddr(const SocketAddr& addr, struct sockaddr_storage& storage, socklen_t& len) {
    std::memset(&storage, 0, sizeof storage);
    if (addr.is_v6) {
        auto* v6 = reinterpret_cast<struct sockaddr_in6*>(&storage);
        v6->sin6_family = AF_INET6;
        v6->sin6_port = htons(addr.port);
        std::memcpy(&v6->sin6_addr, addr.ip.data(), 16);
        len = sizeof(*v6);
    } else {
        auto* v4 = reinterpret_cast<struct sockaddr_in*>(&storage);
        v4->sin_family = AF_INET;
        v4->sin_port = htons(addr.port);
        std::memcpy(&v4->sin_addr, addr.ip.data(), 4);
        len = sizeof(*v4);
    }
}

}  // namespace

UdpSocket::~UdpSocket() {
    if (fd_ >= 0) ::close(fd_);
}

UdpSocket::UdpSocket(UdpSocket&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }

UdpSocket& UdpSocket::operator=(UdpSocket&& other) noexcept {
    if (this != &other) {
        if (fd_ >= 0) ::close(fd_);
        fd_ = other.fd_;
        other.fd_ = -1;
    }
    return *this;
}

UdpSocket UdpSocket::bind(const SocketAddr& addr, bool reuse, size_t buf_size) {
    const int family = addr.is_v6 ? AF_INET6 : AF_INET;
    const int fd = ::socket(family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "socket");
    if (reuse) {
        int one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#if defined(SO_REUSEPORT)
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
#endif
    }
    if (buf_size > 0) {
        const int n = static_cast<int>(buf_size);
        ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &n, sizeof n);
    }
    if (addr.is_v6 && addr.port > 0) {
        int zero = 0;
        ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);
    }
    struct sockaddr_storage storage {};
    socklen_t len = 0;
    to_sockaddr(addr, storage, len);
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&storage), len) != 0) {
        const int err = errno;
        ::close(fd);
        throw std::system_error(err, std::generic_category(), "bind");
    }
    return UdpSocket(fd);
}

UdpSocket UdpSocket::bind_host(const std::string& host_port, bool reuse, size_t buf_size) {
    std::string host = host_port;
    std::string port;
    const size_t colon = host_port.rfind(':');
    if (colon != std::string::npos) {
        host = host_port.substr(0, colon);
        port = host_port.substr(colon + 1);
    } else {
        port = "0";
    }
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
    }
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    struct addrinfo* res = nullptr;
    const int rc = ::getaddrinfo(host.empty() ? nullptr : host.c_str(), port.c_str(), &hints, &res);
    if (rc != 0 || res == nullptr) {
        throw std::runtime_error(std::string("getaddrinfo: ") + gai_strerror(rc));
    }
    SocketAddr addr;
    if (res->ai_family == AF_INET) {
        const auto* v4 = reinterpret_cast<const struct sockaddr_in*>(res->ai_addr);
        std::memcpy(addr.ip.data(), &v4->sin_addr, 4);
        addr.port = ntohs(v4->sin_port);
    } else {
        const auto* v6 = reinterpret_cast<const struct sockaddr_in6*>(res->ai_addr);
        std::memcpy(addr.ip.data(), &v6->sin6_addr, 16);
        addr.is_v6 = true;
        addr.port = ntohs(v6->sin6_port);
    }
    ::freeaddrinfo(res);
    return bind(addr, reuse, buf_size);
}

void UdpSocket::send_to(const uint8_t* data, size_t len, const SocketAddr& addr) const {
    if (fd_ < 0) throw std::runtime_error("UDP socket is closed");
    struct sockaddr_storage storage {};
    socklen_t slen = 0;
    to_sockaddr(addr, storage, slen);
    const ssize_t n =
        ::sendto(fd_, data, len, 0, reinterpret_cast<const struct sockaddr*>(&storage), slen);
    if (n < 0 || static_cast<size_t>(n) != len) {
        throw std::system_error(errno, std::generic_category(), "sendto");
    }
}

std::optional<std::vector<uint8_t>> UdpSocket::recv_from(SocketAddr& from,
                                                          int timeout_ms) const {
    if (fd_ < 0) return std::nullopt;
    if (timeout_ms >= 0) {
        struct pollfd p {};
        p.fd = fd_;
        p.events = POLLIN;
        int rc = 0;
        do {
            rc = ::poll(&p, 1, timeout_ms);
        } while (rc < 0 && errno == EINTR);
        if (rc == 0) return std::nullopt;
        if (rc < 0) throw std::system_error(errno, std::generic_category(), "poll");
    }
    std::vector<uint8_t> buf(65536);
    struct sockaddr_storage storage {};
    socklen_t slen = sizeof storage;
    const ssize_t n =
        ::recvfrom(fd_, buf.data(), buf.size(), 0, reinterpret_cast<struct sockaddr*>(&storage),
                   &slen);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return std::nullopt;
        throw std::system_error(errno, std::generic_category(), "recvfrom");
    }
    buf.resize(static_cast<size_t>(n));
    from = from_sockaddr(reinterpret_cast<const struct sockaddr*>(&storage));
    return buf;
}

std::optional<SocketAddr> UdpSocket::local_addr() const {
    if (fd_ < 0) return std::nullopt;
    struct sockaddr_storage storage {};
    socklen_t len = sizeof storage;
    if (::getsockname(fd_, reinterpret_cast<struct sockaddr*>(&storage), &len) != 0) {
        return std::nullopt;
    }
    return from_sockaddr(reinterpret_cast<const struct sockaddr*>(&storage));
}

}  // namespace hbb_common
