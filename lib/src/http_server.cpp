#include "microdns/http_server.hpp"

#include <cctype>
#include <charconv>
#include <exception>
#include <future>
#include <string_view>
#include <utility>

#include <App.h>

#include <arpa/inet.h>

namespace microdns {

namespace {

std::string_view reason_phrase(int status) {
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Content Too Large";
    case 500: return "Internal Server Error";
    default: return "Unknown";
    }
}

ApiResponse error_response(int status, std::string_view message) {
    return ApiResponse{.status = status,
                       .headers = {{"Content-Type", "application/json"}},
                       .body = nlohmann::json{{"error", message}}};
}

// Writes `response` and finishes the request. With `close`, the connection is
// closed once the response has been sent.
void write_response(uWS::HttpResponse<false>* res, const ApiResponse& response, bool close) {
    const std::string status =
        std::to_string(response.status) + " " + std::string(reason_phrase(response.status));
    const std::string body = response.body_text();
    res->cork([&] {
        res->writeStatus(status);
        for (const auto& [name, value] : response.headers) {
            res->writeHeader(name, value);
        }
        if (response.status == 204) {
            // 204 carries neither a body nor a Content-Length.
            res->endWithoutBody(std::nullopt, close);
        } else if (response.omit_body) {
            res->endWithoutBody(body.size(), close);
        } else {
            res->end(body, close);
        }
    });
}

// Per-request state shared by the data and abort handlers.
struct PendingRequest {
    ApiRequest request;
    bool done = false;  // Responded to or aborted.
};

// Handles one request: collects the body, then answers through the API.
void serve(const Api& api, uWS::HttpResponse<false>* res, uWS::HttpRequest* req) {
    auto pending = std::make_shared<PendingRequest>();
    ApiRequest& request = pending->request;

    request.method = std::string(req->getCaseSensitiveMethod());
    for (auto& c : request.method) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    request.path = std::string(req->getUrl());
    request.query = std::string(req->getQuery());
    for (const auto [name, value] : *req) {
        request.headers.emplace_back(std::string(name), std::string(value));
    }

    res->onAborted([pending] { pending->done = true; });

    // Reject a declared oversized body before reading any of it.
    if (const auto length = req->getHeader("content-length"); !length.empty()) {
        std::size_t declared = 0;
        const auto [end, ec] = std::from_chars(length.data(), length.data() + length.size(), declared);
        if (ec == std::errc::result_out_of_range ||
            (ec == std::errc() && declared > Api::max_body_size)) {
            pending->done = true;
            write_response(res, error_response(413, "request body too large"), true);
            return;
        }
    }

    res->onData([&api, res, pending](std::string_view chunk, bool last) {
        if (pending->done) {
            return;
        }
        ApiRequest& request = pending->request;
        if (request.body.size() + chunk.size() > Api::max_body_size) {
            // The rest of the body is never read, so the connection can't be
            // reused.
            pending->done = true;
            write_response(res, error_response(413, "request body too large"), true);
            return;
        }
        request.body.append(chunk);
        if (!last) {
            return;
        }
        pending->done = true;
        ApiResponse response;
        try {
            response = api.handle(request);
        } catch (const std::exception& e) {
            response = error_response(500, std::string("internal error: ") + e.what());
        } catch (...) {
            response = error_response(500, "internal error");
        }
        write_response(res, response, false);
    });
}

} // namespace

std::expected<std::unique_ptr<HttpServer>, std::string> HttpServer::start(
    const Api& api, const std::string& bind_address, std::uint16_t port) {
    // Only literals: uSockets would otherwise resolve a host name through DNS.
    in6_addr scratch{};
    if (::inet_pton(AF_INET, bind_address.c_str(), &scratch) != 1 &&
        ::inet_pton(AF_INET6, bind_address.c_str(), &scratch) != 1) {
        return std::unexpected("invalid HTTP bind address: " + bind_address);
    }

    std::unique_ptr<HttpServer> server(new HttpServer());
    HttpServer* self = server.get();

    // Resolves to an empty string once listening, or to the startup error.
    std::promise<std::string> started;
    auto started_future = started.get_future();

    self->thread_ = std::thread([self, &api, bind_address, port, &started] {
        uWS::App app;
        if (app.constructorFailed()) {
            started.set_value("cannot create the HTTP event loop");
            return;
        }
        app.any("/*", [&api](auto* res, auto* req) { serve(api, res, req); });

        us_listen_socket_t* listen_socket = nullptr;
        app.listen(bind_address, port, LIBUS_LISTEN_EXCLUSIVE_PORT,
                   [&](us_listen_socket_t* s) { listen_socket = s; });
        if (listen_socket == nullptr) {
            started.set_value("cannot listen for HTTP on " + bind_address + " port " +
                              std::to_string(port));
            return;
        }

        self->port_ = static_cast<std::uint16_t>(
            us_socket_local_port(0, reinterpret_cast<us_socket_t*>(listen_socket)));
        self->loop_ = uWS::Loop::get();
        self->close_app_ = [&app] { app.close(); };
        started.set_value({});
        // `started` may be gone from here on.

        app.run();
    });

    if (std::string error = started_future.get(); !error.empty()) {
        self->thread_.join();
        return std::unexpected(std::move(error));
    }
    return server;
}

HttpServer::~HttpServer() { stop(); }

void HttpServer::stop() {
    if (!thread_.joinable()) {
        return;
    }
    loop_->defer([this] { close_app_(); });
    thread_.join();
}

} // namespace microdns
