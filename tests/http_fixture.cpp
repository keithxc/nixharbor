#include "http_fixture.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>

namespace nh::test {
HttpFixture::HttpFixture(Handler handler, bool concurrent)
    : handler_(std::move(handler)), concurrent_(concurrent) {
    socket_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (socket_ < 0)
        throw std::runtime_error("Fixture socket failed");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || ::listen(socket_, 16)) {
        auto reason = std::string(std::strerror(errno));
        ::close(socket_);
        throw std::runtime_error("Fixture bind/listen failed: " + reason);
    }
    socklen_t length = sizeof(address);
    if (::getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &length)) {
        ::close(socket_);
        throw std::runtime_error("Fixture getsockname failed");
    }
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { serve(); });
}
HttpFixture::~HttpFixture() {
    stopping_ = true;
    if (thread_.joinable())
        thread_.join();
    for (auto& client : clients_)
        client.join();
    ::close(socket_);
}
std::string HttpFixture::url(const std::string& path) const {
    return "http://127.0.0.1:" + std::to_string(port_) + path;
}
std::vector<std::string> HttpFixture::requests() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> result;
    for (const auto& request : requests_)
        result.push_back(request.text);
    return result;
}
std::vector<HttpFixture::Request> HttpFixture::requestLog() const {
    std::lock_guard lock(mutex_);
    return requests_;
}
void HttpFixture::serve() {
    while (!stopping_) {
        // Darwin does not wake a blocked accept when a listening socket is shut down.
        pollfd pending{socket_, POLLIN, 0};
        const auto ready = ::poll(&pending, 1, 50);
        if (ready == 0 || (ready < 0 && errno == EINTR))
            continue;
        if (ready < 0 || stopping_ || !(pending.revents & POLLIN))
            break;
        const int client = ::accept(socket_, nullptr, nullptr);
        if (client < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (concurrent_)
            clients_.emplace_back([this, client] { respond(client); });
        else
            respond(client);
    }
}
void HttpFixture::respond(int client) {
#ifdef SO_NOSIGPIPE
    int yes = 1;
    ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    timeval timeout{1, 0};
    ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    std::string request;
    char buffer[4096];
    while (request.find("\r\n\r\n") == request.npos && request.size() < 16384) {
        auto n = ::recv(client, buffer, sizeof(buffer), 0);
        if (n <= 0)
            break;
        request.append(buffer, static_cast<std::size_t>(n));
    }
    try {
        {
            std::lock_guard lock(mutex_);
            requests_.push_back({request, std::chrono::steady_clock::now()});
        }
        const auto reply = handler_(request);
        // A cancelled/timed-out client must not block the next queued request.
        auto wait = [&](std::chrono::milliseconds delay) {
            const auto end = std::chrono::steady_clock::now() + delay;
            while (!stopping_ && std::chrono::steady_clock::now() < end) {
                pollfd peer{client, POLLIN, 0};
                if (::poll(&peer, 1, 5) > 0) {
                    char byte;
                    const auto n = ::recv(client, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
                    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
                        return false;
                }
            }
            return !stopping_;
        };
        auto send = [&](std::string_view bytes) {
            std::size_t sent = 0;
            while (!stopping_ && sent < bytes.size()) {
#ifdef MSG_NOSIGNAL
                const auto n = ::send(client, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
#else
                const auto n = ::send(client, bytes.data() + sent, bytes.size() - sent, 0);
#endif
                if (n < 0 && errno == EINTR)
                    continue;
                if (n <= 0)
                    return false;
                sent += static_cast<std::size_t>(n);
            }
            return !stopping_;
        };
        std::string response =
            "HTTP/1.1 " + std::to_string(reply.status) +
            " Fixture\r\nConnection: close\r\nContent-Length: " +
            std::to_string(reply.advertised < 0 ? reply.body.size()
                                                : static_cast<std::size_t>(reply.advertised)) +
            "\r\n";
        for (const auto& h : reply.headers)
            response += h + "\r\n";
        response += "\r\n";
        const auto split = std::min(reply.pauseAfter, reply.body.size());
        if (wait(reply.delay) && send(response) && send(std::string_view(reply.body).substr(0, split)) &&
            wait(reply.bodyPause))
            send(std::string_view(reply.body).substr(split));
    } catch (...) { /* Close the connection so the client sees failure. */
    }
    ::shutdown(client, SHUT_RDWR);
    ::close(client);
}
} // namespace nh::test
