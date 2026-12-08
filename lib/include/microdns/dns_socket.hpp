#pragma once

#include <cstdint>
#include <expected>
#include <string>

#include "microdns/unique_fd.hpp"

namespace microdns {

// The DNS listening sockets (spec §4.1): UDP and TCP on the same address and
// port. Both are non-blocking and close-on-exec.
struct DnsSockets {
    UniqueFd udp;
    UniqueFd tcp; // listening
    std::uint16_t port = 0; // the bound port, shared by both
};

// Binds UDP and TCP sockets on `bind_address` (an IPv4 or IPv6 literal) and
// `port`. An IPv6 address is bound with IPV6_V6ONLY off, so "::" is
// dual-stack. UDP reports each datagram's destination address (IP_PKTINFO or
// IPV6_RECVPKTINFO) for replying from it. TCP gets SO_REUSEADDR. With port 0 an ephemeral port is picked
// that is free for both protocols. Fails with a message naming the address,
// port and error.
std::expected<DnsSockets, std::string> open_dns_sockets(const std::string& bind_address,
                                                        std::uint16_t port);

} // namespace microdns
