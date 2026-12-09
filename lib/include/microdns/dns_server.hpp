#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "microdns/cache.hpp"
#include "microdns/config.hpp"
#include "microdns/fault_set.hpp"
#include "microdns/dns_socket.hpp"
#include "microdns/query_log_buffer.hpp"
#include "microdns/record_index.hpp"
#include "microdns/unique_fd.hpp"
#include "microdns/zone_set.hpp"

namespace microdns {

// Writes one query log line plus a newline to stdout in a single call, then
// flushes, so lines from different threads never interleave.
void write_log_line(std::string_view line);

// The DNS transport (spec §4.1): one epoll loop on its own thread serving UDP
// and TCP on the same port. UDP datagrams are answered within the client's
// size limit; TCP connections carry length-prefixed queries, may send several,
// are closed when idle, and are capped in number (connections beyond the cap
// are accepted and closed at once). All socket I/O is non-blocking.
//
// With upstreams configured, queries the answer logic forwards (v2 spec §5,
// §6) are handed to a Forwarder on the same thread: each attempt gets its own
// UDP socket, or a TCP connection when an upstream's UDP reply was truncated.
// A TCP client may have several forwarded queries outstanding; their answers
// are written as they arrive, and the connection stays open (it is not idle)
// until they are.
class DnsServer {
public:
    // Receives each query log line (spec §4.5), without the newline.
    using LogSink = std::function<void(std::string_view line)>;

    struct Options {
        std::string bind_address = "0.0.0.0";
        std::uint16_t port = 53; // 0 picks an ephemeral port
        // Called on the DNS thread for every answered query; empty disables
        // the query log.
        LogSink log{};
        // Receives an entry for every answered query (spec §7); null disables
        // it. Must outlive the server.
        QueryLogBuffer* query_log = nullptr;
        // The zones answers are given for (v2 spec §4); null means none.
        // Must outlive the server.
        const ZoneSet* zones = nullptr;
        std::chrono::milliseconds tcp_idle_timeout{10'000};
        std::size_t max_tcp_connections = 256;
        // Upstream resolvers, tried in order (v2 spec §6); empty disables
        // forwarding.
        std::vector<Upstream> upstreams{};
        // Forwarded queries in flight at once; beyond it clients get SERVFAIL.
        std::size_t max_forwarded_queries = 1024;
        // The answer cache (v3 spec §3); null disables it. Only used with
        // upstreams. Shared with the HTTP thread; must outlive the server.
        Cache* cache = nullptr;
        // Faults checked before any answer (v4 spec §2.2); null means none.
        // Shared with the HTTP thread; must outlive the server.
        const FaultSet* faults = nullptr;
    };

    // Binds the sockets and starts serving `index` on a new thread. `index`
    // must outlive the server. Fails if the address cannot be bound.
    static std::expected<std::unique_ptr<DnsServer>, std::string> start(const RecordIndex& index,
                                                                        Options options);

    DnsServer(const DnsServer&) = delete;
    DnsServer& operator=(const DnsServer&) = delete;

    // Stops the server if it is still running.
    ~DnsServer();

    // The bound port for UDP and TCP (the real one when 0 was requested).
    std::uint16_t port() const { return sockets_.port; }

    // True while the DNS thread is serving. False once the loop has exited,
    // whether through stop() or a failure of its own (spec §2).
    bool running() const { return running_.load(std::memory_order_acquire); }

    // Signals the loop through its eventfd and joins the thread; every socket
    // is closed afterwards. Safe to call more than once, from any thread other
    // than the server's own.
    void stop();

private:
    DnsServer(const RecordIndex& index, Options options, DnsSockets sockets, UniqueFd epoll,
              UniqueFd wake);

    void run();

    const RecordIndex& index_;
    Options options_;
    DnsSockets sockets_;
    UniqueFd epoll_;
    UniqueFd wake_; // eventfd; written by stop()
    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace microdns
