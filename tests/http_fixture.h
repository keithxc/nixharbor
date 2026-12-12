#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace nh::test {
struct HttpReply {
    HttpReply(int code, std::string data, std::vector<std::string> extra = {},
              std::chrono::milliseconds wait = {}, long long length = -1)
        : status(code), body(std::move(data)), headers(std::move(extra)), delay(wait), advertised(length) {}
    int status{200};
    std::string body;
    std::vector<std::string> headers;
    std::chrono::milliseconds delay{};
    // Negative means normal framing. Otherwise advertise this length.
    long long advertised{-1};
    // Send headers and a real body prefix before stalling the transfer.
    std::size_t pauseAfter{std::string::npos};
    std::chrono::milliseconds bodyPause{};
};
class HttpFixture {
  public:
    struct Request {
        std::string text;
        std::chrono::steady_clock::time_point received;
    };
    using Handler = std::function<HttpReply(const std::string&)>;
    explicit HttpFixture(Handler, bool concurrent = false);
    ~HttpFixture();
    HttpFixture(const HttpFixture&) = delete;
    HttpFixture& operator=(const HttpFixture&) = delete;
    std::string url(const std::string& path = "/") const;
    std::vector<std::string> requests() const;
    std::vector<Request> requestLog() const;

  private:
    void serve();
    void respond(int client);
    int socket_{-1};
    unsigned short port_{};
    Handler handler_;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
    bool concurrent_{};
    std::vector<std::thread> clients_;
    mutable std::mutex mutex_;
    std::vector<Request> requests_;
};
} // namespace nh::test
