#include "dns_client.hpp"

#include <cstring>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "microdns/dns_opt.hpp"
#include "microdns/dns_question.hpp"

namespace microdns::test {

namespace {

struct Address {
    sockaddr_storage storage{};
    socklen_t length = 0;
    int family = AF_INET;
};

std::optional<Address> make_address(const std::string& text, std::uint16_t port) {
    Address address;
    auto* v4 = reinterpret_cast<sockaddr_in*>(&address.storage);
    if (inet_pton(AF_INET, text.c_str(), &v4->sin_addr) == 1) {
        v4->sin_family = AF_INET;
        v4->sin_port = htons(port);
        address.length = sizeof(sockaddr_in);
        return address;
    }
    auto* v6 = reinterpret_cast<sockaddr_in6*>(&address.storage);
    if (inet_pton(AF_INET6, text.c_str(), &v6->sin6_addr) == 1) {
        v6->sin6_family = AF_INET6;
        v6->sin6_port = htons(port);
        address.length = sizeof(sockaddr_in6);
        address.family = AF_INET6;
        return address;
    }
    return std::nullopt;
}

void set_timeout(int fd, std::chrono::milliseconds timeout) {
    timeval tv{};
    tv.tv_sec = static_cast<time_t>(timeout.count() / 1000);
    tv.tv_usec = static_cast<suseconds_t>((timeout.count() % 1000) * 1000);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

} // namespace

Bytes make_query(const std::string& name, std::uint16_t type, const QueryOptions& options) {
    WireName wire;
    std::size_t start = 0;
    while (start < name.size()) {
        const auto dot = name.find('.', start);
        const auto end = dot == std::string::npos ? name.size() : dot;
        wire.labels.push_back(name.substr(start, end - start));
        start = end + 1;
    }
    ByteWriter writer;
    NameCompressor compressor;
    Header header;
    header.id = options.id;
    header.opcode = options.opcode;
    header.rd = options.rd;
    header.cd = options.cd;
    header.qdcount = 1;
    header.arcount = options.edns_payload ? 1 : 0;
    encode_header(writer, header);
    encode_question(writer, compressor, Question{wire, type, options.qclass});
    if (options.edns_payload) {
        writer.u8(0);
        writer.u16(type_opt);
        writer.u16(*options.edns_payload);
        writer.u32(options.dnssec_ok ? 0x8000u : 0u);
        writer.u16(0);
    }
    return writer.take();
}

std::optional<DnsResult> decode_result(const Bytes& message) {
    ByteReader reader(message);
    DnsResult result;
    result.size = message.size();
    auto header = decode_header(reader);
    if (!header) {
        return std::nullopt;
    }
    result.header = *header;
    for (int i = 0; i < header->qdcount; ++i) {
        if (!decode_question(reader)) {
            return std::nullopt;
        }
    }
    auto read_section = [&](int count, std::vector<DnsAnswer>& out) {
        for (int i = 0; i < count; ++i) {
            auto name = decode_name(reader);
            auto type = reader.u16();
            auto rrclass = reader.u16();
            auto ttl = reader.u32();
            auto length = reader.u16();
            if (!name || !type || !rrclass || !ttl || !length) {
                return false;
            }
            auto rdata = reader.bytes(*length);
            if (!rdata) {
                return false;
            }
            out.push_back(DnsAnswer{name->to_text(), *type, *ttl, Bytes(rdata->begin(), rdata->end())});
        }
        return true;
    };
    if (!read_section(header->ancount, result.answers) || !read_section(header->nscount, result.authority)) {
        return std::nullopt;
    }
    return result;
}

std::optional<Bytes> udp_exchange(std::uint16_t port, const Bytes& packet,
                                  const std::string& address_text,
                                  std::chrono::milliseconds timeout) {
    const auto address = make_address(address_text, port);
    if (!address) {
        return std::nullopt;
    }
    const int fd = ::socket(address->family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return std::nullopt;
    }
    set_timeout(fd, timeout);
    std::optional<Bytes> response;
    if (::sendto(fd, packet.data(), packet.size(), 0,
                 reinterpret_cast<const sockaddr*>(&address->storage), address->length) ==
        static_cast<ssize_t>(packet.size())) {
        Bytes buffer(65535);
        const ssize_t received = ::recv(fd, buffer.data(), buffer.size(), 0);
        if (received >= 0) {
            buffer.resize(static_cast<std::size_t>(received));
            response = std::move(buffer);
        }
    }
    ::close(fd);
    return response;
}

std::optional<UdpReply> udp_exchange_from(std::uint16_t port, const Bytes& packet,
                                          const std::string& address_text,
                                          std::chrono::milliseconds timeout) {
    const auto address = make_address(address_text, port);
    if (!address) {
        return std::nullopt;
    }
    const int fd = ::socket(address->family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return std::nullopt;
    }
    set_timeout(fd, timeout);
    std::optional<UdpReply> reply;
    if (::sendto(fd, packet.data(), packet.size(), 0,
                 reinterpret_cast<const sockaddr*>(&address->storage), address->length) ==
        static_cast<ssize_t>(packet.size())) {
        Bytes buffer(65535);
        sockaddr_storage source{};
        socklen_t length = sizeof source;
        const ssize_t received = ::recvfrom(fd, buffer.data(), buffer.size(), 0,
                                            reinterpret_cast<sockaddr*>(&source), &length);
        if (received >= 0) {
            buffer.resize(static_cast<std::size_t>(received));
            char text[INET6_ADDRSTRLEN] = {};
            if (source.ss_family == AF_INET) {
                ::inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in&>(source).sin_addr, text,
                            sizeof text);
            } else {
                ::inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6&>(source).sin6_addr, text,
                            sizeof text);
            }
            reply = UdpReply{std::move(buffer), text};
        }
    }
    ::close(fd);
    return reply;
}

TcpDnsClient::TcpDnsClient(std::uint16_t port, const std::string& address_text,
                           std::chrono::milliseconds timeout) {
    const auto address = make_address(address_text, port);
    if (!address) {
        return;
    }
    fd_ = ::socket(address->family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd_ < 0) {
        return;
    }
    set_timeout(fd_, timeout);
    if (::connect(fd_, reinterpret_cast<const sockaddr*>(&address->storage), address->length) !=
        0) {
        ::close(fd_);
        fd_ = -1;
    }
}

TcpDnsClient::~TcpDnsClient() {
    if (fd_ >= 0) {
        ::close(fd_);
    }
}

bool TcpDnsClient::send_raw(const Bytes& bytes) {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const ssize_t n = ::send(fd_, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool TcpDnsClient::send(const Bytes& packet) {
    Bytes framed{static_cast<std::uint8_t>(packet.size() >> 8),
                 static_cast<std::uint8_t>(packet.size() & 0xff)};
    framed.insert(framed.end(), packet.begin(), packet.end());
    return send_raw(framed);
}

bool TcpDnsClient::read_exact(std::uint8_t* data, std::size_t size) {
    std::size_t got = 0;
    while (got < size) {
        const ssize_t n = ::recv(fd_, data + got, size - got, 0);
        if (n <= 0) {
            return false;
        }
        got += static_cast<std::size_t>(n);
    }
    return true;
}

std::optional<Bytes> TcpDnsClient::receive() {
    std::uint8_t prefix[2];
    if (!read_exact(prefix, 2)) {
        return std::nullopt;
    }
    Bytes message((std::size_t{prefix[0]} << 8) | prefix[1]);
    if (!read_exact(message.data(), message.size())) {
        return std::nullopt;
    }
    return message;
}

void TcpDnsClient::reset() {
    linger option{.l_onoff = 1, .l_linger = 0};
    ::setsockopt(fd_, SOL_SOCKET, SO_LINGER, &option, sizeof option);
    ::close(fd_);
    fd_ = -1;
}

bool TcpDnsClient::shutdown_write() { return ::shutdown(fd_, SHUT_WR) == 0; }

bool TcpDnsClient::closed_by_peer() {
    std::uint8_t byte;
    const ssize_t n = ::recv(fd_, &byte, 1, 0);
    return n == 0 || (n < 0 && errno == ECONNRESET);
}

std::optional<Bytes> TcpDnsClient::exchange(const Bytes& packet) {
    if (!send(packet)) {
        return std::nullopt;
    }
    return receive();
}

} // namespace microdns::test
