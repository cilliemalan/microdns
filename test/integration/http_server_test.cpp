#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <format>
#include <memory>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "http_client.hpp"
#include "microdns/api.hpp"
#include "microdns/http_server.hpp"
#include "microdns/record_store.hpp"
#include "microdns/static_files.hpp"

using namespace microdns;
using microdns::test::http_exchange;
using microdns::test::http_request;
using nlohmann::json;

namespace {

class HttpServerTest : public ::testing::Test {
protected:
    void start(std::optional<std::string> key = std::nullopt, StaticFiles client = {}) {
        api_ = std::make_unique<Api>(store_, std::move(key), Api::HealthCheck{}, nullptr, client);
        auto server = HttpServer::start(*api_, "127.0.0.1", 0);
        ASSERT_TRUE(server.has_value()) << server.error();
        server_ = std::move(*server);
    }

    std::uint16_t port() const { return server_->port(); }

    RecordStore store_ = std::move(*RecordStore::open(":memory:"));
    std::unique_ptr<Api> api_;
    std::unique_ptr<HttpServer> server_;
};

} // namespace

TEST_F(HttpServerTest, ReportsEphemeralPortAndServesHealthz) {
    start();
    EXPECT_NE(port(), 0);
    auto r = http_request(port(), "GET", "/healthz");
    ASSERT_TRUE(r);
    EXPECT_EQ(r->status, 200);
    EXPECT_EQ(r->header("content-type"), "application/json");
    EXPECT_EQ(json::parse(r->body), (json{{"status", "ok"}}));
}

TEST_F(HttpServerTest, ServesClientFilesWithoutKey) {
    static constexpr std::array<StaticFile, 2> files{{
        {"/index.html", "text/html; charset=utf-8", "<!doctype html><title>microdns</title>"},
        {"/assets/index-abc123.js", "text/javascript; charset=utf-8", "console.log(1)"},
    }};
    start("s3cret", StaticFiles(files));

    auto index = http_request(port(), "GET", "/");
    ASSERT_TRUE(index);
    EXPECT_EQ(index->status, 200);
    EXPECT_EQ(index->header("content-type"), "text/html; charset=utf-8");
    EXPECT_EQ(index->header("cache-control"), "no-cache");
    EXPECT_EQ(index->body, "<!doctype html><title>microdns</title>");

    auto script = http_request(port(), "GET", "/assets/index-abc123.js");
    ASSERT_TRUE(script);
    EXPECT_EQ(script->status, 200);
    EXPECT_EQ(script->header("cache-control"), "public, max-age=31536000, immutable");
    EXPECT_EQ(script->body, "console.log(1)");

    auto api = http_request(port(), "GET", "/records");
    ASSERT_TRUE(api);
    EXPECT_EQ(api->status, 401);
}

TEST_F(HttpServerTest, PostThenGetWithQueryString) {
    start();
    auto created = http_request(port(), "POST", "/records",
                                R"({"name":"a.test","type":"A","address":"192.0.2.1"})");
    ASSERT_TRUE(created);
    ASSERT_EQ(created->status, 201) << created->body;
    const std::string id = json::parse(created->body).at("id");

    auto listed = http_request(port(), "GET", "/records?name=a.test&type=a");
    ASSERT_TRUE(listed);
    EXPECT_EQ(listed->status, 200);
    auto list = json::parse(listed->body);
    ASSERT_EQ(list.size(), 1u);
    EXPECT_EQ(list[0].at("id"), id);

    auto none = http_request(port(), "GET", "/records?name=b.test");
    ASSERT_TRUE(none);
    EXPECT_EQ(json::parse(none->body), json::array());

    auto deleted = http_request(port(), "DELETE", "/records/" + id);
    ASSERT_TRUE(deleted);
    EXPECT_EQ(deleted->status, 204);
    EXPECT_TRUE(deleted->body.empty());
    EXPECT_FALSE(deleted->header("content-length"));
}

TEST_F(HttpServerTest, MethodIsCaseNormalisedAndErrorsAreJson) {
    start();
    auto r = http_request(port(), "PATCH", "/records");
    ASSERT_TRUE(r);
    EXPECT_EQ(r->status, 405);
    EXPECT_TRUE(json::parse(r->body).contains("error"));

    auto missing = http_request(port(), "GET", "/nope");
    ASSERT_TRUE(missing);
    EXPECT_EQ(missing->status, 404);
}

TEST_F(HttpServerTest, PassesAuthorizationHeader) {
    start("s3cret");
    auto denied = http_request(port(), "GET", "/records");
    ASSERT_TRUE(denied);
    EXPECT_EQ(denied->status, 401);
    EXPECT_EQ(denied->header("www-authenticate"), "Bearer");

    auto allowed =
        http_request(port(), "GET", "/records", {}, {{"Authorization", "Bearer s3cret"}});
    ASSERT_TRUE(allowed);
    EXPECT_EQ(allowed->status, 200);

    auto health = http_request(port(), "GET", "/healthz");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);
}

TEST_F(HttpServerTest, DeclaredOversizedBodyGets413) {
    start();
    auto r = http_exchange(port(), "POST /records HTTP/1.1\r\nHost: x\r\n"
                                   "Content-Length: 1048577\r\n\r\n");
    ASSERT_TRUE(r);
    EXPECT_EQ(r->status, 413);
    EXPECT_TRUE(json::parse(r->body).contains("error"));
}

TEST_F(HttpServerTest, BodyAtTheLimitIsAccepted) {
    start();
    // Valid JSON padded with whitespace to exactly 1 MiB.
    std::string body = R"({"name":"a.test","type":"A","address":"192.0.2.1"})";
    body.resize(Api::max_body_size, ' ');
    auto r = http_request(port(), "POST", "/records", body);
    ASSERT_TRUE(r);
    EXPECT_EQ(r->status, 201) << r->body;
}

TEST_F(HttpServerTest, ChunkedBodyIsCollected) {
    start();
    const std::string part1 = R"({"name":"a.test","type":"A",)";
    const std::string part2 = R"("address":"192.0.2.1"})";
    auto hex = [](std::size_t n) { return std::format("{:x}", n); };
    std::string raw = "POST /records HTTP/1.1\r\nHost: x\r\nConnection: close\r\n"
                      "Transfer-Encoding: chunked\r\n\r\n";
    raw += hex(part1.size()) + "\r\n" + part1 + "\r\n";
    raw += hex(part2.size()) + "\r\n" + part2 + "\r\n0\r\n\r\n";
    auto r = http_exchange(port(), raw);
    ASSERT_TRUE(r);
    EXPECT_EQ(r->status, 201) << r->body;
}

TEST_F(HttpServerTest, KeepAliveServesSeveralRequests) {
    start();
    auto r = http_exchange(port(), "GET /healthz HTTP/1.1\r\nHost: x\r\n\r\n"
                                   "GET /healthz HTTP/1.1\r\nHost: x\r\n\r\n");
    ASSERT_TRUE(r);
    EXPECT_EQ(r->status, 200);
}

TEST_F(HttpServerTest, BusyPortFailsToStart) {
    start();
    auto second = HttpServer::start(*api_, "127.0.0.1", port());
    ASSERT_FALSE(second.has_value());
    EXPECT_NE(second.error().find("cannot listen"), std::string::npos);
}

TEST_F(HttpServerTest, StopClosesListenerAndIsIdempotent) {
    start();
    const auto p = port();
    server_->stop();
    server_->stop();
    EXPECT_FALSE(http_request(p, "GET", "/healthz"));
}

TEST_F(HttpServerTest, StopClosesIdleKeepAliveConnections) {
    start();
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(fd, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port());
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
    const std::string request = "GET /healthz HTTP/1.1\r\nHost: x\r\n\r\n";
    ASSERT_EQ(::send(fd, request.data(), request.size(), MSG_NOSIGNAL),
              static_cast<ssize_t>(request.size()));
    char buf[512];
    ASSERT_GT(::recv(fd, buf, sizeof buf, 0), 0);

    const auto before = std::chrono::steady_clock::now();
    server_->stop();
    EXPECT_LT(std::chrono::steady_clock::now() - before, std::chrono::seconds(2));
    EXPECT_EQ(::recv(fd, buf, sizeof buf, 0), 0);  // Closed by the server.
    ::close(fd);
}

TEST(HttpServer, ListensOnIpv6DualStack) {
    auto store = RecordStore::open(":memory:");
    ASSERT_TRUE(store);
    Api api(*store, std::nullopt);
    auto server = HttpServer::start(api, "::", 0);
    ASSERT_TRUE(server.has_value()) << server.error();
    // The test client connects over IPv4, so this also proves dual-stack.
    auto r = http_request((*server)->port(), "GET", "/healthz");
    ASSERT_TRUE(r);
    EXPECT_EQ(r->status, 200);
}

TEST(HttpServer, InvalidAddressFailsToStart) {
    auto store = RecordStore::open(":memory:");
    ASSERT_TRUE(store);
    Api api(*store, std::nullopt);
    EXPECT_FALSE(HttpServer::start(api, "not-an-address", 0).has_value());
}
