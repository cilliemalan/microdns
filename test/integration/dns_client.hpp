#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "microdns/dns_header.hpp"
#include "microdns/dns_message.hpp"
#include "microdns/wire_name.hpp"

namespace microdns::test {

using Bytes = std::vector<std::uint8_t>;

struct QueryOptions {
    std::uint16_t id = 0x1234;
    Opcode opcode = Opcode::query;
    bool rd = true;
    std::uint16_t qclass = 1;
    std::optional<std::uint16_t> edns_payload{}; // adds an OPT record
    bool dnssec_ok = false;                       // the DO bit; needs edns_payload
    bool cd = false;
};

// Builds a query packet for `name` (dotted text) and `type`.
Bytes make_query(const std::string& name, std::uint16_t type, const QueryOptions& options = {});

// A decoded response: the header and the answer and authority sections.
struct DnsAnswer {
    std::string name;
    std::uint16_t type = 0;
    std::uint32_t ttl = 0;
    Bytes rdata;
};

struct DnsResult {
    Header header;
    std::vector<DnsAnswer> answers;
    std::vector<DnsAnswer> authority;
    std::size_t size = 0; // bytes on the wire (without the TCP prefix)
};

// Decodes a response; nullopt if it is malformed.
std::optional<DnsResult> decode_result(const Bytes& message);

// Sends `packet` over UDP to `address`:`port` and waits up to `timeout` for a
// response. Returns the raw response, or nullopt on a timeout or error.
std::optional<Bytes> udp_exchange(std::uint16_t port, const Bytes& packet,
                                  const std::string& address = "127.0.0.1",
                                  std::chrono::milliseconds timeout = std::chrono::seconds(2));

// A UDP response and the address it came from (without the port).
struct UdpReply {
    Bytes message;
    std::string source;
};

// Like udp_exchange, but also reports the response's source address.
std::optional<UdpReply> udp_exchange_from(std::uint16_t port, const Bytes& packet,
                                          const std::string& address,
                                          std::chrono::milliseconds timeout = std::chrono::seconds(2));

// A blocking TCP DNS client connection with a receive timeout.
class TcpDnsClient {
public:
    // Connects to `address`:`port`; check connected().
    explicit TcpDnsClient(std::uint16_t port, const std::string& address = "127.0.0.1",
                          std::chrono::milliseconds timeout = std::chrono::seconds(2));
    ~TcpDnsClient();
    TcpDnsClient(const TcpDnsClient&) = delete;
    TcpDnsClient& operator=(const TcpDnsClient&) = delete;

    bool connected() const { return fd_ >= 0; }

    // Writes raw bytes (no length prefix added).
    bool send_raw(const Bytes& bytes);
    // Writes `packet` with its 2-byte length prefix.
    bool send(const Bytes& packet);
    // Reads one length-prefixed message; nullopt on timeout, EOF or error.
    std::optional<Bytes> receive();
    // Aborts the connection with a reset (RST) instead of a FIN.
    void reset();
    // Closes the sending half; the server sees EOF but may still answer.
    bool shutdown_write();
    // True if the server has closed the connection (EOF within the timeout).
    bool closed_by_peer();

    // send() then receive().
    std::optional<Bytes> exchange(const Bytes& packet);

private:
    bool read_exact(std::uint8_t* data, std::size_t size);

    int fd_ = -1;
};

} // namespace microdns::test
