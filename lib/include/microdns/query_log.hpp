#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <sys/socket.h>

#include "microdns/dns_header.hpp"
#include "microdns/query_handler.hpp"

namespace microdns {

// The RCODE's mnemonic ("NXDOMAIN"), or "RCODE<n>" for one without a name.
std::string rcode_name(Rcode rcode);

// The QTYPE's mnemonic ("AAAA", "ANY"), or "TYPE<n>" for an unknown one.
std::string qtype_name(std::uint16_t type);

// "address:port" for IPv4 and "[address]:port" for IPv6. IPv4-mapped IPv6
// addresses (from a dual-stack socket) are shown as plain IPv4.
std::string format_endpoint(const sockaddr_storage& address);

// One query log line without the newline (spec §4.5):
// query client=172.17.0.3:41234 proto=udp name=api.test type=A rcode=NOERROR answers=1
// A response without a question (FORMERR) logs "name=- type=-".
std::string format_query_log(std::string_view client, Transport transport,
                             const HandledPacket& handled);

} // namespace microdns
