#include "microdns/dns_socket.hpp"

#include <cerrno>
#include <cstring>
#include <format>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

namespace microdns {

namespace {

struct Endpoint {
    sockaddr_storage address{};
    socklen_t length = 0;
    int family = AF_UNSPEC;
};

std::expected<Endpoint, std::string> make_endpoint(const std::string& text) {
    Endpoint endpoint;
    auto* v4 = reinterpret_cast<sockaddr_in*>(&endpoint.address);
    if (inet_pton(AF_INET, text.c_str(), &v4->sin_addr) == 1) {
        v4->sin_family = AF_INET;
        endpoint.length = sizeof(sockaddr_in);
        endpoint.family = AF_INET;
        return endpoint;
    }
    auto* v6 = reinterpret_cast<sockaddr_in6*>(&endpoint.address);
    if (inet_pton(AF_INET6, text.c_str(), &v6->sin6_addr) == 1) {
        v6->sin6_family = AF_INET6;
        endpoint.length = sizeof(sockaddr_in6);
        endpoint.family = AF_INET6;
        return endpoint;
    }
    return std::unexpected(std::format("invalid bind address \"{}\"", text));
}

void set_port(Endpoint& endpoint, std::uint16_t port) {
    if (endpoint.family == AF_INET) {
        reinterpret_cast<sockaddr_in*>(&endpoint.address)->sin_port = htons(port);
    } else {
        reinterpret_cast<sockaddr_in6*>(&endpoint.address)->sin6_port = htons(port);
    }
}

std::string describe(const std::string& address, std::uint16_t port, std::string_view proto,
                     int error) {
    const bool v6 = address.find(':') != std::string::npos;
    return std::format("cannot bind DNS {} socket to {}{}{}:{}: {}", proto, v6 ? "[" : "",
                       address, v6 ? "]" : "", port, std::strerror(error));
}

// Creates and binds one socket; returns the errno on failure.
std::expected<UniqueFd, int> bind_socket(const Endpoint& endpoint, int type) {
    UniqueFd fd(::socket(endpoint.family, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!fd) {
        return std::unexpected(errno);
    }
    const int on = 1;
    const int off = 0;
    if (endpoint.family == AF_INET6 &&
        ::setsockopt(fd.get(), IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off) != 0) {
        return std::unexpected(errno);
    }
    // Ask for each datagram's destination address so the reply can be sent
    // from it (spec §2). On a dual-stack socket IPv4 datagrams report it as a
    // v4-mapped IPV6_PKTINFO.
    if (type == SOCK_DGRAM && endpoint.family == AF_INET &&
        ::setsockopt(fd.get(), IPPROTO_IP, IP_PKTINFO, &on, sizeof on) != 0) {
        return std::unexpected(errno);
    }
    if (type == SOCK_DGRAM && endpoint.family == AF_INET6 &&
        ::setsockopt(fd.get(), IPPROTO_IPV6, IPV6_RECVPKTINFO, &on, sizeof on) != 0) {
        return std::unexpected(errno);
    }
    if (type == SOCK_STREAM &&
        ::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) != 0) {
        return std::unexpected(errno);
    }
    if (::bind(fd.get(), reinterpret_cast<const sockaddr*>(&endpoint.address), endpoint.length) !=
        0) {
        return std::unexpected(errno);
    }
    if (type == SOCK_STREAM && ::listen(fd.get(), SOMAXCONN) != 0) {
        return std::unexpected(errno);
    }
    return fd;
}

std::uint16_t bound_port(int fd) {
    sockaddr_storage address{};
    socklen_t length = sizeof address;
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        return 0;
    }
    if (address.ss_family == AF_INET) {
        return ntohs(reinterpret_cast<const sockaddr_in&>(address).sin_port);
    }
    return ntohs(reinterpret_cast<const sockaddr_in6&>(address).sin6_port);
}

} // namespace

std::expected<DnsSockets, std::string> open_dns_sockets(const std::string& bind_address,
                                                        std::uint16_t port) {
    auto endpoint = make_endpoint(bind_address);
    if (!endpoint) {
        return std::unexpected(endpoint.error());
    }
    // An ephemeral UDP port may already be taken for TCP; try a few.
    const int attempts = port == 0 ? 16 : 1;
    for (int attempt = 0;; ++attempt) {
        set_port(*endpoint, port);
        auto udp = bind_socket(*endpoint, SOCK_DGRAM);
        if (!udp) {
            return std::unexpected(describe(bind_address, port, "UDP", udp.error()));
        }
        const std::uint16_t chosen = bound_port(udp->get());
        set_port(*endpoint, chosen);
        auto tcp = bind_socket(*endpoint, SOCK_STREAM);
        if (!tcp) {
            if (tcp.error() == EADDRINUSE && attempt + 1 < attempts) {
                continue;
            }
            return std::unexpected(describe(bind_address, chosen, "TCP", tcp.error()));
        }
        return DnsSockets{.udp = std::move(*udp), .tcp = std::move(*tcp), .port = chosen};
    }
}

} // namespace microdns
