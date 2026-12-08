#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "microdns/config.hpp"
#include "microdns/server.hpp"

namespace microdns::test {

// Starts a whole Server in-process on 127.0.0.1 with ephemeral ports, an
// in-memory database (unless db_path is set) and the stdout query log off; stops it
// on teardown.
class ServerFixture : public ::testing::Test {
protected:
    void start(std::optional<std::string> api_key = std::nullopt,
               std::optional<std::string> db_path = std::nullopt,
               std::size_t query_log_size = Config::default_query_log_size,
               std::vector<DomainName> zones = {}) {
        Config config;
        config.bind_address = "127.0.0.1";
        config.dns_port = 0;
        config.http_port = 0;
        config.api_key = std::move(api_key);
        config.db_path = std::move(db_path);
        config.log_queries = false;
        config.query_log_size = query_log_size;
        config.zones = std::move(zones);
        auto server = Server::start(config);
        ASSERT_TRUE(server.has_value()) << server.error();
        server_ = std::move(*server);
    }

    void stop() { server_.reset(); }

    void TearDown() override { stop(); }

    std::uint16_t dns_port() const { return server_->dns_port(); }
    std::uint16_t http_port() const { return server_->http_port(); }

    std::unique_ptr<Server> server_;
};

} // namespace microdns::test
