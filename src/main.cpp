#include <csignal>
#include <iostream>

#include "client_assets.hpp"
#include "microdns/config.hpp"
#include "microdns/dns_server.hpp"
#include "microdns/server.hpp"

// Thin entry point (spec §8, §9): read the config, start the server with the
// embedded web client, and wait for SIGTERM or SIGINT to stop it.
int main() {
    // Block the shutdown signals before any thread starts, so every thread
    // inherits the mask and only sigwait() below receives them.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);

    auto config = microdns::Config::from_env();
    if (!config) {
        std::cerr << "microdns: " << config.error() << '\n';
        return 2;
    }

    auto server = microdns::Server::start(*config, microdns::StaticFiles(microdns::client_assets()));
    if (!server) {
        std::cerr << "microdns: " << server.error() << '\n';
        return 1;
    }
    for (const auto& line : (*server)->startup_log()) {
        microdns::write_log_line(line);
    }

    int received = 0;
    sigwait(&signals, &received);
    microdns::write_log_line("shutting down");
    (*server)->stop();
    return 0;
}
