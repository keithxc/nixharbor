#include "download_internal.h"
#include "filesystem_internal.h"
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <chrono>
#include <cstdio>
#include <exception>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace nh::download_detail {
namespace {
struct CurlGlobal {
    CurlGlobal() {
        if (curl_global_init(CURL_GLOBAL_DEFAULT))
            throw std::runtime_error("curl initialization failed");
    }
    ~CurlGlobal() {
        curl_global_cleanup();
    }
};
using Handle = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
using Url = std::unique_ptr<CURLU, decltype(&curl_url_cleanup)>;
std::string part(CURLU* u, CURLUPart p) {
    char* value = nullptr;
    if (curl_url_get(u, p, &value, 0))
        return {};
    std::string result(value);
    curl_free(value);
    return result;
}
bool number(std::string_view s, std::uint64_t& n) {
    auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    return ec == std::errc{} && end == s.data() + s.size();
}
struct Context {
    int file{-1};
    ~Context() { if (file >= 0) ::close(file); }
    std::stop_token stop;
    const Progress* progress{};
    std::exception_ptr exception;
    std::uint64_t offset{}, size{}, bytes{};
    long status{};
    bool probe{}, validRange{}, invalidRange{}, oversized{};
    std::string location;
};
size_t header(char* data, size_t s, size_t n, void* userdata) noexcept {
    auto& c = *static_cast<Context*>(userdata);
    const auto length = s * n;
    try {
        std::string_view line(data, length);
        if (line.starts_with("HTTP/")) {
            auto pos = line.find(' ');
            c.status = pos == line.npos ? 0 : std::strtol(data + pos + 1, nullptr, 10);
            c.validRange = false;
            c.location.clear();
        } else {
            auto colon = line.find(':');
            if (colon != line.npos) {
                std::string key(line.substr(0, colon));
                std::transform(key.begin(), key.end(), key.begin(),
                               [](unsigned char ch) { return std::tolower(ch); });
                auto value = line.substr(colon + 1);
                while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
                    value.remove_prefix(1);
                while (!value.empty() &&
                       (value.back() == '\r' || value.back() == '\n' || value.back() == ' '))
                    value.remove_suffix(1);
                if (key == "location")
                    c.location = value;
                if (key == "content-range") {
                    std::uint64_t start{}, end{}, total{};
                    auto dash = value.find('-'), slash = value.find('/');
                    c.validRange = value.starts_with("bytes ") && dash != value.npos && slash != value.npos &&
                                   number(value.substr(6, dash - 6), start) &&
                                   number(value.substr(dash + 1, slash - dash - 1), end) &&
                                   number(value.substr(slash + 1), total) && start == c.offset &&
                                   end >= start && end < total &&
                                   (c.probe || (total == c.size && end == total - 1));
                }
            }
        }
        return length;
    } catch (...) {
        c.exception = std::current_exception();
        return 0;
    }
}
size_t write(char* data, size_t s, size_t n, void* userdata) noexcept {
    auto& c = *static_cast<Context*>(userdata);
    const auto length = s * n;
    try {
        if (c.stop.stop_requested())
            return 0;
        if (c.status >= 300 && c.status < 400)
            return length; // discarded redirect bodies
        if (c.status != 200 && c.status != 206)
            return 0;
        if ((c.offset || c.status == 206) && (c.status != 206 || !c.validRange)) {
            c.invalidRange = true;
            return 0;
        }
        const auto limit = c.probe ? std::uint64_t{65536} : c.size - c.offset;
        if (length > limit - c.bytes) {
            if (!c.probe)
                c.oversized = true;
            // A range-ignoring probe remains bounded and still measures actual received bytes.
            if (c.probe)
                c.bytes += limit - c.bytes;
            return 0;
        }
        if (!c.probe) {
            std::size_t written = 0;
            while (written < length) {
                auto count = ::write(c.file, data + written, length - written);
                if (count < 0 && errno == EINTR)
                    continue;
                if (count <= 0)
                    return 0;
                written += static_cast<std::size_t>(count);
            }
        }
        c.bytes += length;
        if (*c.progress)
            (*c.progress)(c.offset + c.bytes, c.size);
        return length;
    } catch (...) {
        c.exception = std::current_exception();
        return 0;
    }
}
int progress(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) noexcept {
    return static_cast<Context*>(userdata)->stop.stop_requested() ? 1 : 0;
}
Response once(const std::string& url, const std::filesystem::path& path, std::uint64_t offset,
              std::uint64_t size, bool probe, std::stop_token stop, const Progress& cb,
              const Limits& limits) {
    static CurlGlobal global;
    Handle curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl)
        throw std::runtime_error("curl allocation failed");
    Context c;
    c.stop = stop;
    c.progress = &cb;
    c.offset = offset;
    c.size = size;
    c.probe = probe;
    if (!probe) {
        c.file = file_detail::openFile(path, O_WRONLY | O_CREAT);
        file_detail::validateFd(c.file);
        if (offset) {
            if (::lseek(c.file, 0, SEEK_END) != static_cast<off_t>(offset))
                throw std::runtime_error("Download partial changed");
        } else if (::ftruncate(c.file, 0))
            throw std::runtime_error("Cannot reset download cache");
    }
    auto set = [&](CURLoption option, auto value) {
        if (curl_easy_setopt(curl.get(), option, value) != CURLE_OK)
            throw std::runtime_error("Unsupported curl option");
    };
    set(CURLOPT_URL, url.c_str());
    set(CURLOPT_FOLLOWLOCATION, 0L); // validate every redirect before connecting
#if LIBCURL_VERSION_NUM >= 0x075500
    set(CURLOPT_PROTOCOLS_STR, "https,http");
    set(CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
    set(CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS | CURLPROTO_HTTP));
    set(CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
#endif
    set(CURLOPT_SSL_VERIFYPEER, 1L);
    set(CURLOPT_SSL_VERIFYHOST, 2L);
    set(CURLOPT_NOSIGNAL, 1L);
    set(CURLOPT_CONNECTTIMEOUT_MS, limits.connectMs);
    set(CURLOPT_TIMEOUT_MS, probe ? limits.probeMs : limits.transferMs);
    set(CURLOPT_LOW_SPEED_LIMIT, 1L);
    set(CURLOPT_LOW_SPEED_TIME, 10L);
    set(CURLOPT_USERAGENT, "NixHarbor/0.1.0");
    set(CURLOPT_HTTP_CONTENT_DECODING, 0L);
    set(CURLOPT_HEADERFUNCTION, &header);
    set(CURLOPT_HEADERDATA, &c);
    set(CURLOPT_WRITEFUNCTION, &write);
    set(CURLOPT_WRITEDATA, &c);
    set(CURLOPT_NOPROGRESS, 0L);
    set(CURLOPT_XFERINFOFUNCTION, &progress);
    set(CURLOPT_XFERINFODATA, &c);
    if (url.starts_with("http://"))
        set(CURLOPT_PROXY, ""); // literal loopback only
    std::string range = probe ? "0-65535" : std::to_string(offset) + "-";
    if (probe || offset)
        set(CURLOPT_RANGE, range.c_str());
    char errors[CURL_ERROR_SIZE]{};
    set(CURLOPT_ERRORBUFFER, errors);
    const auto begin = std::chrono::steady_clock::now();
    const auto code = curl_easy_perform(curl.get());
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    if (!probe) {
        const int fd = c.file;
        c.file = -1;
        const int synced = ::fsync(fd);
        const int closed = ::close(fd);
        if (synced || closed)
            throw std::runtime_error("Cannot flush downloaded data to disk");
    }
    if (c.exception)
        std::rethrow_exception(c.exception);
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    double firstByte = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_STARTTRANSFER_TIME, &firstByte);
    Response result;
    result.code = code;
    result.status = status;
    result.bytes = c.bytes;
    result.milliseconds = static_cast<long>(firstByte * 1000);
    result.speed = c.bytes / std::max(0.000001, std::chrono::duration<double>(elapsed).count());
    result.invalidRange =
        c.invalidRange || (offset && (status == 200 || status == 416)) || (status == 206 && !c.validRange);
    result.oversized = c.oversized;
    result.location = c.location;
    result.error = *errors ? errors : curl_easy_strerror(code);
    return result;
}
} // namespace
bool safeUrl(const std::string& url) {
    if (url.empty() || url.size() > 2048 || url.find('\0') != std::string::npos ||
        url.find_first_of("\r\n\t ") != std::string::npos)
        return false;
    Url parsed(curl_url(), curl_url_cleanup);
    if (!parsed || curl_url_set(parsed.get(), CURLUPART_URL, url.c_str(), 0))
        return false;
    if (!part(parsed.get(), CURLUPART_USER).empty() || !part(parsed.get(), CURLUPART_PASSWORD).empty())
        return false;
    auto scheme = part(parsed.get(), CURLUPART_SCHEME), host = part(parsed.get(), CURLUPART_HOST);
    return (scheme == "https" && !host.empty()) ||
           (scheme == "http" && (host == "127.0.0.1" || host == "[::1]"));
}
Response transfer(const std::string& initial, const std::filesystem::path& path, std::uint64_t offset,
                  std::uint64_t size, bool probe, std::stop_token stop, const Progress& cb,
                  const Limits& limits) {
    if (!probe && offset > size)
        throw std::runtime_error("Invalid download offset");
    std::string url = initial;
    std::string scheme = initial.substr(0, initial.find(':'));
    std::transform(scheme.begin(), scheme.end(), scheme.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    const bool requireTls = scheme == "https";
    const auto begin = std::chrono::steady_clock::now();
    for (unsigned redirects = 0; redirects <= 5; ++redirects) {
        if (stop.stop_requested())
            throw std::runtime_error("Download cancelled");
        Url parsed(curl_url(), curl_url_cleanup);
        const bool parsedOk =
            parsed && curl_url_set(parsed.get(), CURLUPART_URL, url.c_str(), 0) == CURLUE_OK;
        if (!safeUrl(url) || !parsedOk || (requireTls && part(parsed.get(), CURLUPART_SCHEME) != "https"))
            throw std::runtime_error("Unsafe download URL or redirect");
        auto bounded = limits;
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin)
                .count();
        auto& timeout = probe ? bounded.probeMs : bounded.transferMs;
        if (elapsed >= timeout)
            throw std::runtime_error("Download timeout");
        timeout -= static_cast<long>(elapsed);
        auto response = once(url, path, offset, size, probe, stop, cb, bounded);
        if (response.status < 300 || response.status >= 400 || response.location.empty())
            return response;
        Url target(curl_url(), curl_url_cleanup);
        if (!target || curl_url_set(target.get(), CURLUPART_URL, url.c_str(), 0) ||
            curl_url_set(target.get(), CURLUPART_URL, response.location.c_str(), 0))
            throw std::runtime_error("Invalid redirect URL");
        url = part(target.get(), CURLUPART_URL);
    }
    throw std::runtime_error("Too many download redirects");
}
std::vector<std::string> mirrors(const Artifact& a, Region region) {
    std::vector<std::string> urls;
    auto append = [&](const auto& list) {
        for (const auto& u : list)
            if (std::find(urls.begin(), urls.end(), u) == urls.end())
                urls.push_back(u);
    };
    if (region == Region::China) {
        append(a.cn);
        append(a.global);
    } else {
        append(a.global);
        append(a.cn);
    }
    return urls;
}
std::vector<Probe> probe(const Artifact& a, Region region, std::stop_token stop, const Limits& limits) {
    std::vector<Probe> result;
    for (const auto& url : mirrors(a, region)) {
        if (stop.stop_requested())
            throw std::runtime_error("Download cancelled");
        Probe p;
        p.url = url;
        try {
            auto r = transfer(url, {}, 0, a.size, true, stop, {}, limits);
            p.reachable = (r.status == 200 || r.status == 206) && !r.invalidRange &&
                          (r.code == CURLE_OK || (r.code == CURLE_WRITE_ERROR && r.bytes == 65536));
            p.milliseconds = r.milliseconds;
            p.bytesPerSecond = p.reachable ? r.speed : 0;
        } catch (const std::runtime_error&) {
            if (stop.stop_requested())
                throw;
        }
        result.push_back(std::move(p));
    }
    if (region == Region::Auto)
        std::stable_sort(result.begin(), result.end(), [](const auto& l, const auto& r) {
            if (l.reachable != r.reachable)
                return l.reachable;
            return l.milliseconds < r.milliseconds;
        });
    return result;
}
} // namespace nh::download_detail
namespace nh {
std::vector<Probe> probeMirrors(const Artifact& a, Region region, std::stop_token stop) {
    return download_detail::probe(a, region, stop, {});
}
} // namespace nh
