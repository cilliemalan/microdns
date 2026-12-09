#include "microdns/dns_server.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>

#include "microdns/forwarder.hpp"
#include "microdns/query_handler.hpp"
#include "microdns/query_log.hpp"

namespace microdns {

void write_log_line(std::string_view line) {
    std::string text;
    text.reserve(line.size() + 1);
    text.append(line);
    text.push_back('\n');
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
}

namespace {

using Clock = std::chrono::steady_clock;

// Datagrams handled per wakeup before giving TCP a turn.
constexpr int udp_batch = 64;
// Stop reading from a TCP client while this much output is still unsent.
constexpr std::size_t max_pending_output = 256 * 1024;

struct Connection {
    UniqueFd fd;
    std::string client;
    std::vector<std::uint8_t> in;
    std::vector<std::uint8_t> out;
    std::size_t out_sent = 0;
    Clock::time_point last_active;
    bool peer_closed = false;
    std::uint32_t registered = 0; // events currently in the epoll set
    std::size_t forwarding = 0;   // forwarded queries awaiting an answer

    std::size_t pending() const { return out.size() - out_sent; }
};

// A datagram's destination address: `v4` on an IPv4 socket, `v6` (v4-mapped
// for IPv4 clients) on an IPv6 one.
struct LocalAddress {
    in_addr v4{};
    in6_addr v6{};
    int ifindex = 0;
};

// The client of a forwarded query, and what its answer needs.
struct ForwardClient {
    Query query;
    std::size_t limit = max_message_size;
    std::vector<ResourceRecord> chain; // a local CNAME chain to complete
    // Where to cache the reply, and the generation it must still match.
    std::optional<Question> cache_question;
    std::uint64_t generation = 0;
    Transport transport = Transport::udp;
    std::string client; // formatted, for the log
    // UDP: where the answer goes, and from which local address.
    sockaddr_storage address{};
    socklen_t length = 0;
    std::optional<LocalAddress> local;
    // TCP: the connection's key in the connection map.
    int connection = -1;
    // The socket of the current attempt; -1 with none open.
    int upstream_fd = -1;
};

// One attempt's socket to an upstream.
struct UpstreamSocket {
    UniqueFd fd;
    Forwarder::Id id = 0;
    Transport transport = Transport::udp;
    Upstream upstream;
    // TCP only.
    bool connected = false;
    std::vector<std::uint8_t> out; // the length-prefixed query
    std::size_t out_sent = 0;
    std::vector<std::uint8_t> in;
};

// The socket address of an upstream; false when its address does not parse.
bool to_sockaddr(const Upstream& upstream, sockaddr_storage& address, socklen_t& length) {
    address = {};
    auto* v4 = reinterpret_cast<sockaddr_in*>(&address);
    if (inet_pton(AF_INET, upstream.address.c_str(), &v4->sin_addr) == 1) {
        v4->sin_family = AF_INET;
        v4->sin_port = htons(upstream.port);
        length = sizeof(sockaddr_in);
        return true;
    }
    auto* v6 = reinterpret_cast<sockaddr_in6*>(&address);
    if (inet_pton(AF_INET6, upstream.address.c_str(), &v6->sin6_addr) == 1) {
        v6->sin6_family = AF_INET6;
        v6->sin6_port = htons(upstream.port);
        length = sizeof(sockaddr_in6);
        return true;
    }
    return false;
}

// The sender of a datagram as an Upstream, for comparing with the expected one.
Upstream from_sockaddr(const sockaddr_storage& address) {
    char text[INET6_ADDRSTRLEN] = {};
    if (address.ss_family == AF_INET) {
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(&address);
        ::inet_ntop(AF_INET, &v4->sin_addr, text, sizeof text);
        return Upstream{text, ntohs(v4->sin_port)};
    }
    if (address.ss_family == AF_INET6) {
        const auto* v6 = reinterpret_cast<const sockaddr_in6*>(&address);
        ::inet_ntop(AF_INET6, &v6->sin6_addr, text, sizeof text);
        return Upstream{text, ntohs(v6->sin6_port)};
    }
    return Upstream{"", 0};
}

Forwarder::Id action_id(const Forwarder::Action& action) {
    return std::visit([](const auto& a) { return a.id; }, action);
}

// Room for one IP_PKTINFO or IPV6_PKTINFO control message.
constexpr std::size_t control_size =
    std::max(CMSG_SPACE(sizeof(in_pktinfo)), CMSG_SPACE(sizeof(in6_pktinfo)));

bool epoll_add(int epoll, int fd, std::uint32_t events) {
    epoll_event event{};
    event.events = events;
    event.data.fd = fd;
    return ::epoll_ctl(epoll, EPOLL_CTL_ADD, fd, &event) == 0;
}

class Loop {
public:
    Loop(const RecordIndex& index, const DnsServer::Options& options, int epoll, int wake, int udp,
         int tcp)
        : index_(index), zones_(options.zones != nullptr ? *options.zones : no_zones()),
          options_(options), epoll_(epoll), wake_(wake), udp_(udp), tcp_(tcp),
          buffer_(max_message_size), forwarder_(options.upstreams),
          forwarding_(!options.upstreams.empty()),
          cache_(forwarding_ ? options.cache : nullptr) {}

    void run() {
        std::array<epoll_event, 64> events;
        for (;;) {
            const int n = ::epoll_wait(epoll_, events.data(), static_cast<int>(events.size()),
                                       next_timeout());
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return;
            }
            for (int i = 0; i < n; ++i) {
                const int fd = events[i].data.fd;
                if (fd == wake_) {
                    return;
                }
                if (fd == udp_) {
                    serve_udp();
                } else if (fd == tcp_) {
                    accept_connections();
                } else if (upstream_sockets_.contains(fd)) {
                    serve_upstream(fd, events[i].events);
                } else {
                    serve_connection(fd, events[i].events);
                }
            }
            close_idle();
            for (auto& action : forwarder_.expire(Clock::now())) {
                perform(std::move(action));
            }
        }
    }

private:
    void log(const sockaddr_storage& client, Transport transport, const HandledPacket& handled) {
        if (options_.log || options_.query_log) {
            log(format_endpoint(client), transport, handled);
        }
    }

    // Writes the stdout line and records the query log API entry.
    void log(const std::string& client, Transport transport, const HandledPacket& handled) {
        if (options_.log) {
            options_.log(format_query_log(client, transport, handled));
        }
        if (options_.query_log) {
            options_.query_log->record(
                make_query_log_entry(std::chrono::system_clock::now(), client, transport, handled));
        }
    }

    // Answers queued datagrams. Each reply leaves from the address its query
    // arrived at (spec §2), so a client of a wildcard bind sees the address it
    // asked. A response that cannot be sent right away is dropped; the client
    // will retry.
    void serve_udp() {
        for (int i = 0; i < udp_batch; ++i) {
            sockaddr_storage client{};
            iovec in{buffer_.data(), buffer_.size()};
            alignas(cmsghdr) std::array<std::byte, control_size> control{};
            msghdr message{};
            message.msg_name = &client;
            message.msg_namelen = sizeof client;
            message.msg_iov = &in;
            message.msg_iovlen = 1;
            message.msg_control = control.data();
            message.msg_controllen = control.size();
            const ssize_t received = ::recvmsg(udp_, &message, MSG_DONTWAIT);
            if (received < 0) {
                return; // EAGAIN, or an error reported for an earlier send
            }
            const socklen_t length = message.msg_namelen;
            const auto local = arrival_address(message, client.ss_family);
            try {
                const std::span packet(buffer_.data(), static_cast<std::size_t>(received));
                auto handling = handle_or_forward(index_, zones_, packet, Transport::udp, forwarding_, cache_,
                                                  options_.faults);
                if (auto* handled = std::get_if<HandledPacket>(&handling)) {
                    if (!handled->dropped) {
                        send_reply(handled->message, client, length, local);
                    }
                    log(client, Transport::udp, *handled);
                } else if (auto* forward = std::get_if<ForwardQuery>(&handling)) {
                    ForwardClient target;
                    target.query = std::move(forward->query);
                    target.limit = forward->limit;
                    target.chain = std::move(forward->chain);
                    target.cache_question = std::move(forward->cache_question);
                    target.generation = forward->generation;
                    target.transport = Transport::udp;
                    target.client = format_endpoint(client);
                    target.address = client;
                    target.length = length;
                    target.local = local;
                    start_forward(forward->message, std::move(target));
                }
            } catch (...) {
                // One bad query must not stop the server.
            }
        }
    }

    // The address a datagram was sent to, from its packet-info control
    // message. On an IPv6 socket an IPv4 destination is returned v4-mapped.
    static std::optional<LocalAddress> arrival_address(msghdr& message, int family) {
        for (cmsghdr* c = CMSG_FIRSTHDR(&message); c != nullptr; c = CMSG_NXTHDR(&message, c)) {
            if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_PKTINFO) {
                in_pktinfo info{};
                std::memcpy(&info, CMSG_DATA(c), sizeof info);
                LocalAddress local;
                if (family == AF_INET6) {
                    local.v6.s6_addr[10] = 0xff;
                    local.v6.s6_addr[11] = 0xff;
                    std::memcpy(&local.v6.s6_addr[12], &info.ipi_addr, 4);
                } else {
                    local.v4 = info.ipi_addr;
                }
                local.ifindex = info.ipi_ifindex;
                return local;
            }
            if (c->cmsg_level == IPPROTO_IPV6 && c->cmsg_type == IPV6_PKTINFO) {
                in6_pktinfo info{};
                std::memcpy(&info, CMSG_DATA(c), sizeof info);
                LocalAddress local;
                local.v6 = info.ipi6_addr;
                local.ifindex = static_cast<int>(info.ipi6_ifindex);
                return local;
            }
        }
        return std::nullopt;
    }

    // Sends one datagram, from `local` when it is known. If the kernel
    // refuses that source (say the address went away), the route picks one.
    void send_reply(const std::vector<std::uint8_t>& reply, const sockaddr_storage& client,
                    socklen_t length, const std::optional<LocalAddress>& local) {
        iovec out{const_cast<std::uint8_t*>(reply.data()), reply.size()};
        alignas(cmsghdr) std::array<std::byte, control_size> control{};
        msghdr message{};
        message.msg_name = const_cast<sockaddr_storage*>(&client);
        message.msg_namelen = length;
        message.msg_iov = &out;
        message.msg_iovlen = 1;
        if (local) {
            message.msg_control = control.data();
            message.msg_controllen = control.size();
            cmsghdr* c = CMSG_FIRSTHDR(&message);
            if (client.ss_family == AF_INET) {
                in_pktinfo info{};
                info.ipi_spec_dst = local->v4;
                c->cmsg_level = IPPROTO_IP;
                c->cmsg_type = IP_PKTINFO;
                c->cmsg_len = CMSG_LEN(sizeof info);
                std::memcpy(CMSG_DATA(c), &info, sizeof info);
                message.msg_controllen = CMSG_SPACE(sizeof info);
            } else {
                in6_pktinfo info{};
                info.ipi6_addr = local->v6;
                // Only a link-local source needs the interface pinned; leave
                // the rest to the routing table.
                if (IN6_IS_ADDR_LINKLOCAL(&local->v6)) {
                    info.ipi6_ifindex = static_cast<unsigned>(local->ifindex);
                }
                c->cmsg_level = IPPROTO_IPV6;
                c->cmsg_type = IPV6_PKTINFO;
                c->cmsg_len = CMSG_LEN(sizeof info);
                std::memcpy(CMSG_DATA(c), &info, sizeof info);
                message.msg_controllen = CMSG_SPACE(sizeof info);
            }
        }
        if (::sendmsg(udp_, &message, MSG_DONTWAIT | MSG_NOSIGNAL) >= 0 || !local ||
            errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        }
        message.msg_control = nullptr;
        message.msg_controllen = 0;
        ::sendmsg(udp_, &message, MSG_DONTWAIT | MSG_NOSIGNAL);
    }

    void accept_connections() {
        for (;;) {
            sockaddr_storage client{};
            socklen_t length = sizeof client;
            UniqueFd fd(::accept4(tcp_, reinterpret_cast<sockaddr*>(&client), &length,
                                  SOCK_NONBLOCK | SOCK_CLOEXEC));
            if (!fd) {
                return;
            }
            if (connections_.size() >= options_.max_tcp_connections) {
                continue; // over the cap: closed right away
            }
            if (!epoll_add(epoll_, fd.get(), EPOLLIN)) {
                continue;
            }
            const int key = fd.get();
            Connection& connection = connections_[key];
            connection.fd = std::move(fd);
            connection.client = format_endpoint(client);
            connection.last_active = Clock::now();
            connection.registered = EPOLLIN;
        }
    }

    void serve_connection(int fd, std::uint32_t events) {
        const auto it = connections_.find(fd);
        if (it == connections_.end()) {
            return;
        }
        Connection& connection = it->second;
        bool ok = true;
        if (events & (EPOLLIN | EPOLLHUP | EPOLLERR)) {
            ok = read_from(connection);
        }
        if (ok) {
            busy_connection_ = fd;
            answer_frames(connection);
            busy_connection_ = -1;
            ok = flush(connection);
        }
        if (!ok || ((events & (EPOLLHUP | EPOLLERR)) && !(connection.registered & EPOLLIN))) {
            close_connection(it);
            return;
        }
        settle(it);
    }

    // Closes a connection that is finished (the client closed it and every
    // answer is sent), otherwise updates its epoll interest.
    void settle(std::unordered_map<int, Connection>::iterator it) {
        Connection& connection = it->second;
        if (connection.peer_closed && connection.pending() == 0 && connection.forwarding == 0) {
            close_connection(it);
            return;
        }
        update_interest(connection);
    }

    // Reads everything available. False on a socket error.
    bool read_from(Connection& connection) {
        if (connection.peer_closed || connection.pending() >= max_pending_output) {
            return true;
        }
        for (;;) {
            const ssize_t received = ::recv(connection.fd.get(), buffer_.data(), buffer_.size(), 0);
            if (received > 0) {
                connection.in.insert(connection.in.end(), buffer_.begin(),
                                      buffer_.begin() + received);
                connection.last_active = Clock::now();
                if (static_cast<std::size_t>(received) < buffer_.size()) {
                    return true;
                }
                continue;
            }
            if (received == 0) {
                connection.peer_closed = true;
                return true;
            }
            if (errno == EINTR) {
                continue;
            }
            return errno == EAGAIN || errno == EWOULDBLOCK;
        }
    }

    // Answers each complete length-prefixed query in the input buffer, while
    // the output backlog allows.
    void answer_frames(Connection& connection) {
        std::size_t consumed = 0;
        auto& in = connection.in;
        while (in.size() - consumed >= 2 && connection.pending() < max_pending_output) {
            const std::size_t length = (std::size_t{in[consumed]} << 8) | in[consumed + 1];
            if (in.size() - consumed - 2 < length) {
                break;
            }
            const std::span query(in.data() + consumed + 2, length);
            consumed += 2 + length;
            try {
                auto handling = handle_or_forward(index_, zones_, query, Transport::tcp, forwarding_, cache_,
                                                  options_.faults);
                if (auto* handled = std::get_if<HandledPacket>(&handling)) {
                    if (!handled->dropped) {
                        append_frame(connection, handled->message);
                    }
                    log(connection.client, Transport::tcp, *handled);
                } else if (auto* forward = std::get_if<ForwardQuery>(&handling)) {
                    ForwardClient target;
                    target.query = std::move(forward->query);
                    target.limit = forward->limit;
                    target.chain = std::move(forward->chain);
                    target.cache_question = std::move(forward->cache_question);
                    target.generation = forward->generation;
                    target.transport = Transport::tcp;
                    target.client = connection.client;
                    target.connection = connection.fd.get();
                    ++connection.forwarding;
                    start_forward(forward->message, std::move(target));
                }
            } catch (...) {
                // One bad query must not stop the server.
            }
        }
        in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(consumed));
    }

    static void append_frame(Connection& connection, const std::vector<std::uint8_t>& message) {
        const std::size_t size = message.size();
        connection.out.push_back(static_cast<std::uint8_t>(size >> 8));
        connection.out.push_back(static_cast<std::uint8_t>(size & 0xff));
        connection.out.insert(connection.out.end(), message.begin(), message.end());
    }

    // Sends as much pending output as the socket takes. False on an error.
    bool flush(Connection& connection) {
        while (connection.pending() > 0) {
            const ssize_t sent =
                ::send(connection.fd.get(), connection.out.data() + connection.out_sent,
                       connection.pending(), MSG_NOSIGNAL);
            if (sent > 0) {
                connection.out_sent += static_cast<std::size_t>(sent);
                connection.last_active = Clock::now();
                continue;
            }
            if (sent < 0 && errno == EINTR) {
                continue;
            }
            if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                return true;
            }
            return false;
        }
        connection.out.clear();
        connection.out_sent = 0;
        return true;
    }

    void update_interest(Connection& connection) {
        std::uint32_t events = 0;
        if (!connection.peer_closed && connection.pending() < max_pending_output) {
            events |= EPOLLIN;
        }
        if (connection.pending() > 0) {
            events |= EPOLLOUT;
        }
        if (events != connection.registered) {
            epoll_event event{};
            event.events = events;
            event.data.fd = connection.fd.get();
            ::epoll_ctl(epoll_, EPOLL_CTL_MOD, connection.fd.get(), &event);
            connection.registered = events;
        }
    }

    void close_connection(std::unordered_map<int, Connection>::iterator it) {
        cancel_forwards_of(it->first);
        ::epoll_ctl(epoll_, EPOLL_CTL_DEL, it->first, nullptr);
        connections_.erase(it);
    }

    // Milliseconds until the next connection goes idle or forwarded query
    // times out, or -1 with neither.
    int next_timeout() const {
        auto earliest = Clock::time_point::max();
        for (const auto& [fd, connection] : connections_) {
            if (connection.forwarding == 0) {
                earliest = std::min(earliest, connection.last_active + options_.tcp_idle_timeout);
            }
        }
        if (const auto deadline = forwarder_.next_deadline()) {
            earliest = std::min(earliest, *deadline);
        }
        if (earliest == Clock::time_point::max()) {
            return -1;
        }
        const auto remaining = earliest - Clock::now();
        if (remaining <= Clock::duration::zero()) {
            return 0;
        }
        // Round up so the wakeup is never early.
        return static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(remaining).count());
    }

    void close_idle() {
        const auto now = Clock::now();
        for (auto it = connections_.begin(); it != connections_.end();) {
            if (it->second.forwarding == 0 && now - it->second.last_active >= options_.tcp_idle_timeout) {
                ::epoll_ctl(epoll_, EPOLL_CTL_DEL, it->first, nullptr);
                it = connections_.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Hands a query to the forwarder (v2 spec §6), or answers SERVFAIL when
    // too many are already in flight.
    void start_forward(std::span<const std::uint8_t> packet, ForwardClient client) {
        if (forwarder_.in_flight() >= options_.max_forwarded_queries) {
            deliver(client, forwarded_response(client.query, client.limit, std::nullopt, client.chain));
            return;
        }
        auto action = forwarder_.start(packet, Clock::now());
        forwards_.emplace(action_id(action), std::move(client));
        perform(std::move(action));
    }

    // Carries out a forwarder action. A socket that cannot be opened counts as
    // a failed attempt, so the next upstream is tried at once.
    void perform(Forwarder::Action action) {
        for (;;) {
            if (auto* finish = std::get_if<Forwarder::Finish>(&action)) {
                finish_forward(*finish);
                return;
            }
            const auto& send = std::get<Forwarder::Send>(action);
            if (open_upstream(send)) {
                return;
            }
            auto next = forwarder_.on_error(send.id, Clock::now());
            if (!next) {
                return;
            }
            action = std::move(*next);
        }
    }

    // Opens the socket for one attempt and sends the query (TCP sends once
    // connected). Closes the query's earlier socket first.
    bool open_upstream(const Forwarder::Send& send) {
        const auto client = forwards_.find(send.id);
        if (client == forwards_.end()) {
            return false;
        }
        close_upstream(client->second.upstream_fd);
        client->second.upstream_fd = -1;

        UpstreamSocket socket;
        socket.id = send.id;
        socket.transport = send.transport;
        socket.upstream = forwarder_.upstreams()[send.upstream];
        sockaddr_storage address{};
        socklen_t length = 0;
        if (!to_sockaddr(socket.upstream, address, length)) {
            return false;
        }
        const int type = send.transport == Transport::udp ? SOCK_DGRAM : SOCK_STREAM;
        socket.fd = UniqueFd(::socket(address.ss_family, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        if (!socket.fd) {
            return false;
        }
        const int fd = socket.fd.get();
        const int connected = ::connect(fd, reinterpret_cast<const sockaddr*>(&address), length);
        std::uint32_t events = EPOLLIN;
        if (send.transport == Transport::udp) {
            // A connected UDP socket only receives from the upstream, and
            // reports an ICMP error as a failed recv.
            if (connected != 0 ||
                ::send(fd, send.message.data(), send.message.size(), MSG_NOSIGNAL) < 0) {
                return false;
            }
        } else {
            if (connected != 0 && errno != EINPROGRESS) {
                return false;
            }
            socket.connected = connected == 0;
            const std::size_t size = send.message.size();
            socket.out.push_back(static_cast<std::uint8_t>(size >> 8));
            socket.out.push_back(static_cast<std::uint8_t>(size & 0xff));
            socket.out.insert(socket.out.end(), send.message.begin(), send.message.end());
            events |= EPOLLOUT;
        }
        if (!epoll_add(epoll_, fd, events)) {
            return false;
        }
        client->second.upstream_fd = fd;
        upstream_sockets_.emplace(fd, std::move(socket));
        return true;
    }

    void close_upstream(int fd) {
        if (fd < 0) {
            return;
        }
        if (const auto it = upstream_sockets_.find(fd); it != upstream_sockets_.end()) {
            ::epoll_ctl(epoll_, EPOLL_CTL_DEL, fd, nullptr);
            upstream_sockets_.erase(it);
        }
    }

    void serve_upstream(int fd, std::uint32_t events) {
        const auto it = upstream_sockets_.find(fd);
        if (it == upstream_sockets_.end()) {
            return;
        }
        if (it->second.transport == Transport::udp) {
            read_udp_reply(it->second);
        } else {
            serve_tcp_upstream(it->second, events);
        }
    }

    // The attempt's socket failed: on to the next upstream.
    void upstream_failed(Forwarder::Id id) {
        if (auto action = forwarder_.on_error(id, Clock::now())) {
            perform(std::move(*action));
        }
    }

    // Reads datagrams until one is accepted (which may close the socket).
    void read_udp_reply(UpstreamSocket& socket) {
        const Forwarder::Id id = socket.id;
        for (;;) {
            sockaddr_storage from{};
            socklen_t length = sizeof from;
            const ssize_t received = ::recvfrom(socket.fd.get(), buffer_.data(), buffer_.size(),
                                                MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&from), &length);
            if (received < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    upstream_failed(id);
                }
                return;
            }
            auto action = forwarder_.on_reply(
                id, from_sockaddr(from), Transport::udp,
                std::span(buffer_.data(), static_cast<std::size_t>(received)), Clock::now());
            if (action) {
                perform(std::move(*action));
                return;
            }
        }
    }

    // Connects, writes the length-prefixed query, then reads one framed
    // reply. Any failure, an early close, or a reply the forwarder ignores
    // moves on to the next upstream.
    void serve_tcp_upstream(UpstreamSocket& socket, std::uint32_t events) {
        const Forwarder::Id id = socket.id;
        const int fd = socket.fd.get();
        if (events & EPOLLERR) {
            upstream_failed(id);
            return;
        }
        if (!socket.connected && (events & (EPOLLOUT | EPOLLHUP))) {
            int error = 0;
            socklen_t size = sizeof error;
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0) {
                upstream_failed(id);
                return;
            }
            socket.connected = true;
        }
        if (!socket.connected) {
            return;
        }
        if (socket.out_sent < socket.out.size()) {
            while (socket.out_sent < socket.out.size()) {
                const ssize_t sent = ::send(fd, socket.out.data() + socket.out_sent,
                                            socket.out.size() - socket.out_sent, MSG_NOSIGNAL);
                if (sent > 0) {
                    socket.out_sent += static_cast<std::size_t>(sent);
                } else if (sent < 0 && errno == EINTR) {
                    continue;
                } else if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    return;
                } else {
                    upstream_failed(id);
                    return;
                }
            }
            epoll_event event{};
            event.events = EPOLLIN;
            event.data.fd = fd;
            ::epoll_ctl(epoll_, EPOLL_CTL_MOD, fd, &event);
        }
        bool closed = false;
        for (;;) {
            const ssize_t received = ::recv(fd, buffer_.data(), buffer_.size(), MSG_DONTWAIT);
            if (received > 0) {
                socket.in.insert(socket.in.end(), buffer_.begin(), buffer_.begin() + received);
                continue;
            }
            if (received == 0) {
                closed = true;
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                upstream_failed(id);
                return;
            }
            break;
        }
        auto& in = socket.in;
        if (in.size() >= 2) {
            const std::size_t length = (std::size_t{in[0]} << 8) | in[1];
            if (in.size() - 2 >= length) {
                const std::vector<std::uint8_t> reply(in.begin() + 2,
                                                      in.begin() + 2 + static_cast<std::ptrdiff_t>(length));
                auto action = forwarder_.on_reply(id, socket.upstream, Transport::tcp, reply, Clock::now());
                if (action) {
                    perform(std::move(*action));
                } else {
                    upstream_failed(id);
                }
                return;
            }
        }
        if (closed || (events & EPOLLHUP)) {
            upstream_failed(id);
        }
    }

    // The forwarder is done with a query: cache the reply where v3 spec §3.1
    // allows, then answer the client. The forwarder has already retried a
    // truncated reply over TCP, so this is the final one.
    void finish_forward(const Forwarder::Finish& finish) {
        const auto it = forwards_.find(finish.id);
        if (it == forwards_.end()) {
            return;
        }
        ForwardClient client = std::move(it->second);
        forwards_.erase(it);
        close_upstream(client.upstream_fd);
        std::optional<std::span<const std::uint8_t>> reply;
        if (finish.reply) {
            reply = std::span<const std::uint8_t>(*finish.reply);
        }
        // Stored first, so the client's next query already finds it.
        if (cache_ != nullptr && client.cache_question && reply) {
            cache_->store(*client.cache_question, *reply, client.generation);
        }
        deliver(client, forwarded_response(client.query, client.limit, reply, client.chain));
    }

    // Sends a forwarded query's answer to its client and logs it.
    void deliver(const ForwardClient& client, const HandledPacket& handled) {
        if (client.transport == Transport::udp) {
            send_reply(handled.message, client.address, client.length, client.local);
            log(client.client, Transport::udp, handled);
            return;
        }
        const auto it = connections_.find(client.connection);
        if (it == connections_.end()) {
            return;
        }
        Connection& connection = it->second;
        append_frame(connection, handled.message);
        log(client.client, Transport::tcp, handled);
        if (connection.forwarding > 0) {
            --connection.forwarding;
        }
        if (client.connection == busy_connection_) {
            return; // serve_connection flushes once it has read every frame
        }
        if (!flush(connection)) {
            close_connection(it);
            return;
        }
        settle(it);
    }

    // Drops the forwarded queries of a TCP connection that is closing.
    void cancel_forwards_of(int connection) {
        for (auto it = forwards_.begin(); it != forwards_.end();) {
            if (it->second.transport == Transport::tcp && it->second.connection == connection) {
                forwarder_.cancel(it->first);
                close_upstream(it->second.upstream_fd);
                it = forwards_.erase(it);
            } else {
                ++it;
            }
        }
    }

    // The zone set used when the options carry none.
    static const ZoneSet& no_zones() {
        static const ZoneSet empty;
        return empty;
    }

    const RecordIndex& index_;
    const ZoneSet& zones_;
    const DnsServer::Options& options_;
    int epoll_;
    int wake_;
    int udp_;
    int tcp_;
    std::vector<std::uint8_t> buffer_;
    std::unordered_map<int, Connection> connections_;
    Forwarder forwarder_;
    bool forwarding_;
    Cache* cache_; // null without a cache or without upstreams
    std::unordered_map<Forwarder::Id, ForwardClient> forwards_;
    std::unordered_map<int, UpstreamSocket> upstream_sockets_; // by fd
    int busy_connection_ = -1; // the connection whose frames are being answered
};

} // namespace

std::expected<std::unique_ptr<DnsServer>, std::string> DnsServer::start(const RecordIndex& index,
                                                                        Options options) {
    auto sockets = open_dns_sockets(options.bind_address, options.port);
    if (!sockets) {
        return std::unexpected(sockets.error());
    }
    UniqueFd epoll(::epoll_create1(EPOLL_CLOEXEC));
    UniqueFd wake(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
    if (!epoll || !wake || !epoll_add(epoll.get(), wake.get(), EPOLLIN) ||
        !epoll_add(epoll.get(), sockets->udp.get(), EPOLLIN) ||
        !epoll_add(epoll.get(), sockets->tcp.get(), EPOLLIN)) {
        return std::unexpected(std::string("cannot set up the DNS event loop"));
    }
    std::unique_ptr<DnsServer> server(new DnsServer(index, std::move(options), std::move(*sockets),
                                                    std::move(epoll), std::move(wake)));
    server->running_.store(true, std::memory_order_release);
    server->thread_ = std::thread([raw = server.get()] { raw->run(); });
    return server;
}

DnsServer::DnsServer(const RecordIndex& index, Options options, DnsSockets sockets,
                     UniqueFd epoll, UniqueFd wake)
    : index_(index), options_(std::move(options)), sockets_(std::move(sockets)),
      epoll_(std::move(epoll)), wake_(std::move(wake)) {}

DnsServer::~DnsServer() { stop(); }

void DnsServer::run() {
    try {
        Loop loop(index_, options_, epoll_.get(), wake_.get(), sockets_.udp.get(),
                  sockets_.tcp.get());
        loop.run();
        // Connections close as the loop goes out of scope.
    } catch (...) {
        // The loop is gone either way; running() reports it.
    }
    running_.store(false, std::memory_order_release);
}

void DnsServer::stop() {
    if (!thread_.joinable()) {
        return;
    }
    const std::uint64_t one = 1;
    [[maybe_unused]] const auto written = ::write(wake_.get(), &one, sizeof one);
    thread_.join();
    sockets_.udp.reset();
    sockets_.tcp.reset();
}

} // namespace microdns
