#include "microdns/server.hpp"

#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace microdns {

Server::Server(Config config, RecordStore store)
    : config_(std::move(config)), store_(std::make_unique<RecordStore>(std::move(store))) {}

std::expected<std::unique_ptr<Server>, std::string> Server::start(const Config& config,
                                                                    StaticFiles client) {
    const auto started = std::chrono::system_clock::now();
    auto store = RecordStore::open(config.db_path.value_or(":memory:"), config.zones);
    if (!store) {
        return std::unexpected(std::move(store.error()));
    }
    std::unique_ptr<Server> server(new Server(config, std::move(*store)));

    DnsServer::Options dns_options{.bind_address = config.bind_address, .port = config.dns_port};
    dns_options.zones = &server->store_->zones();
    dns_options.upstreams = config.upstreams;
    dns_options.faults = server->faults_.get();
    if (config.cache_size > 0) {
        server->cache_ = std::make_unique<Cache>(config.cache_size, config.cache_max_ttl);
        dns_options.cache = server->cache_.get();
        server->store_->set_cache(server->cache_.get());
    }
    if (config.log_queries) {
        server->log_ = std::make_unique<LogQueue>(LogQueue::default_capacity, write_log_line);
        dns_options.log = [log = server->log_.get()](std::string_view line) {
            log->push(std::string(line));
        };
    }
    if (config.query_log_size > 0) {
        server->queries_ = std::make_unique<QueryLogBuffer>(config.query_log_size);
        dns_options.query_log = server->queries_.get();
    }
    auto dns = DnsServer::start(server->store_->index(), std::move(dns_options));
    if (!dns) {
        return std::unexpected(std::format("cannot start DNS server: {}", dns.error()));
    }
    server->dns_ = std::move(*dns);
    std::vector<std::string> upstreams;
    for (const Upstream& upstream : config.upstreams) {
        upstreams.push_back(upstream.str());
    }
    server->api_ = std::make_unique<Api>(
        *server->store_, Api::Options{.api_key = config.api_key,
                                      .dns_running = [dns = server->dns_.get()] { return dns->running(); },
                                      .query_log = server->queries_.get(),
                                      .client = client,
                                      .cache = server->cache_.get(),
                                      .faults = server->faults_.get(),
                                      .started = started,
                                      .upstreams = std::move(upstreams)});

    auto http = HttpServer::start(*server->api_, config.http_bind(), config.http_port);
    if (!http) {
        return std::unexpected(std::format("cannot start HTTP server: {}", http.error()));
    }
    server->http_ = std::move(*http);
    return server;
}

Server::~Server() { stop(); }

std::vector<std::string> Server::startup_log() const {
    return startup_log_lines(config_, dns_port(), http_port(), store_->zones().list());
}

void Server::stop() {
    if (http_) {
        http_->stop();
    }
    if (dns_) {
        dns_->stop();
    }
    // After the DNS thread, so every line it queued is written.
    if (log_) {
        log_->stop();
    }
}

} // namespace microdns
