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

#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>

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

    std::size_t pending() const { return out.size() - out_sent; }
};

// A datagram's destination address: `v4` on an IPv4 socket, `v6` (v4-mapped
// for IPv4 clients) on an IPv6 one.
struct LocalAddress {
    in_addr v4{};
    in6_addr v6{};
    int ifindex = 0;
};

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
          buffer_(max_message_size) {}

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
                } else {
                    serve_connection(fd, events[i].events);
                }
            }
            close_idle();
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
                auto handled = handle_query(
                    index_, zones_, std::span(buffer_.data(), static_cast<std::size_t>(received)),
                    Transport::udp);
                if (!handled) {
                    continue;
                }
                send_reply(handled->message, client, length, local);
                log(client, Transport::udp, *handled);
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
            answer_frames(connection);
            ok = flush(connection);
        }
        if (!ok || (connection.peer_closed && connection.pending() == 0) ||
            ((events & (EPOLLHUP | EPOLLERR)) && !(connection.registered & EPOLLIN))) {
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
                auto handled = handle_query(index_, zones_, query, Transport::tcp);
                if (!handled) {
                    continue;
                }
                const std::size_t size = handled->message.size();
                connection.out.push_back(static_cast<std::uint8_t>(size >> 8));
                connection.out.push_back(static_cast<std::uint8_t>(size & 0xff));
                connection.out.insert(connection.out.end(), handled->message.begin(),
                                      handled->message.end());
                log(connection.client, Transport::tcp, *handled);
            } catch (...) {
                // One bad query must not stop the server.
            }
        }
        in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(consumed));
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
        ::epoll_ctl(epoll_, EPOLL_CTL_DEL, it->first, nullptr);
        connections_.erase(it);
    }

    // Milliseconds until the next connection goes idle, or -1 with none open.
    int next_timeout() const {
        if (connections_.empty()) {
            return -1;
        }
        auto earliest = Clock::time_point::max();
        for (const auto& [fd, connection] : connections_) {
            earliest = std::min(earliest, connection.last_active);
        }
        const auto remaining = earliest + options_.tcp_idle_timeout - Clock::now();
        if (remaining <= Clock::duration::zero()) {
            return 0;
        }
        // Round up so the wakeup is never early.
        return static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(remaining).count());
    }

    void close_idle() {
        const auto now = Clock::now();
        for (auto it = connections_.begin(); it != connections_.end();) {
            if (now - it->second.last_active >= options_.tcp_idle_timeout) {
                ::epoll_ctl(epoll_, EPOLL_CTL_DEL, it->first, nullptr);
                it = connections_.erase(it);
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
