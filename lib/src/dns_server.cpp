#include "microdns/dns_server.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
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
        : index_(index), options_(options), epoll_(epoll), wake_(wake), udp_(udp), tcp_(tcp),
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
        if (options_.log) {
            options_.log(format_query_log(format_endpoint(client), transport, handled));
        }
    }

    void log(const std::string& client, Transport transport, const HandledPacket& handled) {
        if (options_.log) {
            options_.log(format_query_log(client, transport, handled));
        }
    }

    // Answers queued datagrams. A response that cannot be sent right away is
    // dropped; the client will retry.
    void serve_udp() {
        for (int i = 0; i < udp_batch; ++i) {
            sockaddr_storage client{};
            socklen_t length = sizeof client;
            const ssize_t received =
                ::recvfrom(udp_, buffer_.data(), buffer_.size(), MSG_DONTWAIT,
                           reinterpret_cast<sockaddr*>(&client), &length);
            if (received < 0) {
                return; // EAGAIN, or an error reported for an earlier send
            }
            try {
                auto handled = handle_query(
                    index_, std::span(buffer_.data(), static_cast<std::size_t>(received)),
                    Transport::udp);
                if (!handled) {
                    continue;
                }
                ::sendto(udp_, handled->message.data(), handled->message.size(),
                         MSG_DONTWAIT | MSG_NOSIGNAL, reinterpret_cast<sockaddr*>(&client),
                         length);
                log(client, Transport::udp, *handled);
            } catch (...) {
                // One bad query must not stop the server.
            }
        }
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
                auto handled = handle_query(index_, query, Transport::tcp);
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

    const RecordIndex& index_;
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
    server->thread_ = std::thread([raw = server.get()] { raw->run(); });
    return server;
}

DnsServer::DnsServer(const RecordIndex& index, Options options, DnsSockets sockets,
                     UniqueFd epoll, UniqueFd wake)
    : index_(index), options_(std::move(options)), sockets_(std::move(sockets)),
      epoll_(std::move(epoll)), wake_(std::move(wake)) {}

DnsServer::~DnsServer() { stop(); }

void DnsServer::run() {
    Loop loop(index_, options_, epoll_.get(), wake_.get(), sockets_.udp.get(),
              sockets_.tcp.get());
    loop.run();
    // Connections close as the loop goes out of scope.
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
