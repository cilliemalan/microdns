#include "http_client.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace microdns::test {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// Parses a complete response head plus as much body as `data` holds. Returns
// nullopt until the head is complete; sets `complete` when the body is too.
std::optional<HttpResult> parse(const std::string& data, bool eof, bool& complete) {
    complete = false;
    const auto head_end = data.find("\r\n\r\n");
    if (head_end == std::string::npos) {
        return std::nullopt;
    }
    HttpResult result;
    std::string_view head(data.data(), head_end);
    auto line_end = head.find("\r\n");
    std::string_view status_line = head.substr(0, line_end);
    if (!status_line.starts_with("HTTP/1.1 ") || status_line.size() < 12) {
        return std::nullopt;
    }
    result.status = std::atoi(std::string(status_line.substr(9, 3)).c_str());
    while (line_end != std::string_view::npos) {
        head.remove_prefix(line_end + 2);
        line_end = head.find("\r\n");
        std::string_view line = head.substr(0, line_end);
        auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        std::string_view value = line.substr(colon + 1);
        while (!value.empty() && value.front() == ' ') {
            value.remove_prefix(1);
        }
        result.headers.emplace_back(lower(line.substr(0, colon)), std::string(value));
    }
    result.body = data.substr(head_end + 4);
    if (auto length = result.header("content-length")) {
        auto n = static_cast<std::size_t>(std::stoull(*length));
        complete = result.body.size() >= n;
        result.body.resize(std::min(result.body.size(), n));
    } else {
        complete = eof || result.status == 204;
    }
    return result;
}

} // namespace

std::optional<std::string> HttpResult::header(std::string_view name) const {
    const std::string key = lower(name);
    for (const auto& [k, v] : headers) {
        if (k == key) {
            return v;
        }
    }
    return std::nullopt;
}

std::optional<HttpResult> http_exchange(std::uint16_t port, std::string_view raw) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return std::nullopt;
    }
    timeval timeout{.tv_sec = 5, .tv_usec = 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    std::optional<HttpResult> result;
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) {
        bool sent = true;
        while (!raw.empty()) {
            const ssize_t n = ::send(fd, raw.data(), raw.size(), MSG_NOSIGNAL);
            if (n <= 0) {
                sent = false;
                break;
            }
            raw.remove_prefix(static_cast<std::size_t>(n));
        }
        std::string data;
        char buf[4096];
        while (sent) {
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n < 0) {
                break;
            }
            data.append(buf, static_cast<std::size_t>(n));
            bool complete = false;
            auto parsed = parse(data, n == 0, complete);
            if (complete) {
                result = std::move(parsed);
                break;
            }
            if (n == 0) {
                break;
            }
        }
    }
    ::close(fd);
    return result;
}

std::optional<HttpResult> http_request(
    std::uint16_t port, std::string_view method, std::string_view target, std::string_view body,
    const std::vector<std::pair<std::string, std::string>>& headers) {
    std::string raw;
    raw.append(method).append(" ").append(target).append(" HTTP/1.1\r\n");
    raw.append("Host: 127.0.0.1\r\nConnection: close\r\n");
    for (const auto& [name, value] : headers) {
        raw.append(name).append(": ").append(value).append("\r\n");
    }
    if (!body.empty() || method == "POST") {
        raw.append("Content-Type: application/json\r\n");
        raw.append("Content-Length: ").append(std::to_string(body.size())).append("\r\n");
    }
    raw.append("\r\n").append(body);
    return http_exchange(port, raw);
}

} // namespace microdns::test
