#include "microdns/query_log.hpp"

#include <charconv>
#include <format>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "microdns/record_type.hpp"

namespace microdns {

std::string rcode_name(Rcode rcode) {
    switch (rcode) {
    case Rcode::noerror: return "NOERROR";
    case Rcode::formerr: return "FORMERR";
    case Rcode::servfail: return "SERVFAIL";
    case Rcode::nxdomain: return "NXDOMAIN";
    case Rcode::notimp: return "NOTIMP";
    case Rcode::refused: return "REFUSED";
    case Rcode::badvers: return "BADVERS";
    }
    return std::format("RCODE{}", static_cast<std::uint16_t>(rcode));
}

std::string qtype_name(std::uint16_t type) {
    if (const auto stored = record_type_from_code(type)) {
        return std::string(to_string(*stored));
    }
    switch (type) {
    case 2: return "NS";
    case 6: return "SOA";
    case 12: return "PTR";
    case 33: return "SRV";
    case 65: return "HTTPS";
    case qtype_any: return "ANY";
    default: return std::format("TYPE{}", type);
    }
}

std::optional<std::uint16_t> qtype_from_name(std::string_view name) {
    std::string upper(name);
    for (char& c : upper) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    if (upper.starts_with("TYPE") && upper.size() > 4) {
        unsigned value = 0;
        const char* first = upper.data() + 4;
        const char* last = upper.data() + upper.size();
        auto [ptr, ec] = std::from_chars(first, last, value);
        if (ec != std::errc{} || ptr != last || value > 65535) {
            return std::nullopt;
        }
        // Any code is accepted in this form, also one with a mnemonic.
        return static_cast<std::uint16_t>(value);
    }
    if (auto type = parse_record_type(upper)) {
        return type_code(*type);
    }
    for (const std::uint16_t code : {std::uint16_t{2}, std::uint16_t{6}, std::uint16_t{65}, qtype_any}) {
        if (qtype_name(code) == upper) {
            return code;
        }
    }
    return std::nullopt;
}

std::string_view source_name(QuerySource source) {
    switch (source) {
    case QuerySource::forwarded:
        return "forwarded";
    case QuerySource::cached:
        return "cached";
    case QuerySource::fault:
        return "fault";
    case QuerySource::local:
        break;
    }
    return "local";
}

std::string format_endpoint(const sockaddr_storage& address) {
    char text[INET6_ADDRSTRLEN] = {};
    if (address.ss_family == AF_INET) {
        const auto& v4 = reinterpret_cast<const sockaddr_in&>(address);
        inet_ntop(AF_INET, &v4.sin_addr, text, sizeof text);
        return std::format("{}:{}", text, ntohs(v4.sin_port));
    }
    if (address.ss_family == AF_INET6) {
        const auto& v6 = reinterpret_cast<const sockaddr_in6&>(address);
        const std::uint16_t port = ntohs(v6.sin6_port);
        if (IN6_IS_ADDR_V4MAPPED(&v6.sin6_addr)) {
            inet_ntop(AF_INET, &v6.sin6_addr.s6_addr[12], text, sizeof text);
            return std::format("{}:{}", text, port);
        }
        inet_ntop(AF_INET6, &v6.sin6_addr, text, sizeof text);
        return std::format("[{}]:{}", text, port);
    }
    return "unknown";
}

std::string format_query_log(std::string_view client, Transport transport,
                             const HandledPacket& handled) {
    std::string name = "-";
    std::string type = "-";
    if (handled.question) {
        name = handled.question->name.to_text();
        type = qtype_name(handled.question->type);
    }
    return std::format("query client={} proto={} name={} type={} rcode={} answers={} source={}", client,
                       transport == Transport::udp ? "udp" : "tcp", name, type,
                       handled.dropped ? std::string("-") : rcode_name(handled.rcode), handled.answers,
                       source_name(handled.source));
}

} // namespace microdns
