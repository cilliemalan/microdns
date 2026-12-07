#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "microdns/api.hpp"

namespace uWS {
struct Loop;
}

namespace microdns {

// The HTTP transport for the API (spec §5): a uWebSockets event loop on its own
// thread. Each request's body is collected (up to Api::max_body_size; beyond
// that the request gets 413 and the connection is closed), turned into an
// ApiRequest, handled, and the ApiResponse is written back.
class HttpServer {
public:
    // Binds `bind_address` (an IPv4 or IPv6 literal, not a host name; "::" is
    // dual-stack) and
    // `port` (0 picks an ephemeral port), then starts serving on a new thread.
    // `api` must outlive the server. Fails if the address cannot be bound.
    static std::expected<std::unique_ptr<HttpServer>, std::string> start(
        const Api& api, const std::string& bind_address, std::uint16_t port);

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    // Stops the server if it is still running.
    ~HttpServer();

    // The bound port (the real one when 0 was requested).
    std::uint16_t port() const { return port_; }

    // Closes the listening socket and every open connection, ends the event
    // loop and joins its thread. Safe to call more than once, from any thread
    // other than the server's own.
    void stop();

private:
    HttpServer() = default;

    std::thread thread_;
    uWS::Loop* loop_ = nullptr;
    std::uint16_t port_ = 0;
    // Closes the app; set by the server thread, only run on it (via defer).
    std::function<void()> close_app_;
};

} // namespace microdns
