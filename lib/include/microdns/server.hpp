#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

#include "microdns/api.hpp"
#include "microdns/config.hpp"
#include "microdns/dns_server.hpp"
#include "microdns/fault_set.hpp"
#include "microdns/http_server.hpp"
#include "microdns/log_queue.hpp"
#include "microdns/query_log_buffer.hpp"
#include "microdns/record_store.hpp"
#include "microdns/startup_log.hpp"
#include "microdns/static_files.hpp"

namespace microdns {

// The whole microdns server (spec §9): the record store, the DNS thread and
// the HTTP loop, started from a Config. The integration tests and main() both
// run it in-process.
class Server {
public:
    // Opens the database, loads the index, then binds and starts the DNS and
    // HTTP servers. Returns a message on any startup failure (database, bind);
    // nothing is left running in that case. `client` is the web client served
    // over HTTP; its table must outlive the server.
    static std::expected<std::unique_ptr<Server>, std::string> start(const Config& config,
                                                                     StaticFiles client = {});

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Stops the server if it is still running.
    ~Server();

    // The bound DNS port for UDP and TCP (the real one when 0 was requested).
    std::uint16_t dns_port() const { return dns_->port(); }

    // The bound HTTP port (the real one when 0 was requested).
    std::uint16_t http_port() const { return http_->port(); }

    // The answer cache; null when MICRODNS_CACHE_SIZE is 0.
    Cache* cache() const { return cache_.get(); }

    // startup_log_lines() for this server's config and bound ports.
    std::vector<std::string> startup_log() const;

    // Stops the HTTP loop and the DNS thread, joins both, then writes the
    // remaining query log lines. Safe to call more
    // than once, from any thread other than the servers' own.
    void stop();

private:
    Server(Config config, RecordStore store);

    Config config_;
    // Declared before the servers that use them, so they are destroyed last.
    std::unique_ptr<RecordStore> store_;
    // The answer cache; null when MICRODNS_CACHE_SIZE is 0.
    std::unique_ptr<Cache> cache_;
    // The faults (v4 spec §2), shared by the DNS thread and the API.
    std::unique_ptr<FaultSet> faults_ = std::make_unique<FaultSet>();
    // Query log API buffer; null when MICRODNS_QUERY_LOG_SIZE is 0.
    std::unique_ptr<QueryLogBuffer> queries_;
    std::unique_ptr<Api> api_;
    // Stdout query log queue; null when the query log is off.
    std::unique_ptr<LogQueue> log_;
    std::unique_ptr<DnsServer> dns_;
    std::unique_ptr<HttpServer> http_;
};

} // namespace microdns
