#include "download_internal.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <string_view>

namespace nh::download_detail {
namespace {
using Clock = std::chrono::steady_clock;
using Handle = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
using Url = std::unique_ptr<CURLU, decltype(&curl_url_cleanup)>;
using Multi = std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)>;
constexpr std::uint64_t sampleLimit = 65536;
std::string urlPart(CURLU* url, CURLUPart part) {
    char* raw = nullptr;
    if (curl_url_get(url, part, &raw, 0))
        return {};
    std::string result(raw);
    curl_free(raw);
    return result;
}
struct Global {
    Global() {
        if (curl_global_init(CURL_GLOBAL_DEFAULT))
            throw std::runtime_error("curl initialization failed");
    }
    ~Global() { curl_global_cleanup(); }
};
struct Candidate {
    Probe result;
    std::string current, location;
    Handle easy{nullptr, curl_easy_cleanup};
    Clock::time_point started{}, first{};
    std::uint64_t bytes{}, rangeBytes{}, headerBytes{};
    std::optional<std::uint64_t> contentLength;
    long status{};
    unsigned redirects{};
    bool range{}, rangeSeen{}, capped{}, active{}, tls{};
};
bool integer(std::string_view text, std::uint64_t& value) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size();
}
size_t headers(char* data, size_t size, size_t count, void* user) noexcept {
    auto& c = *static_cast<Candidate*>(user);
    const auto length = size * count;
    try {
        c.headerBytes += length;
        if (c.headerBytes > 32768)
            return 0;
        std::string_view line(data, length);
        if (line.starts_with("HTTP/")) {
            const auto space = line.find(' ');
            c.status = space == line.npos ? 0 : std::strtol(data + space + 1, nullptr, 10);
            c.range = false;
            c.rangeSeen = false;
            c.contentLength.reset();
            c.rangeBytes = 0;
            c.location.clear();
        } else if (const auto colon = line.find(':'); colon != line.npos) {
            std::string key(line.substr(0, colon));
            std::transform(key.begin(), key.end(), key.begin(),
                           [](unsigned char ch) { return std::tolower(ch); });
            auto value = line.substr(colon + 1);
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
                value.remove_prefix(1);
            while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' '))
                value.remove_suffix(1);
            if (key == "location") {
                if (value.size() > 2048)
                    return 0;
                c.location = value;
            }
            if (key == "content-length") {
                std::uint64_t bytes{};
                if (!integer(value, bytes) || (c.contentLength && *c.contentLength != bytes))
                    return 0;
                c.contentLength = bytes;
            }
            if (key == "content-range") {
                if (c.rangeSeen)
                    return 0;
                c.rangeSeen = true;
                std::uint64_t start{}, end{}, total{};
                const auto dash = value.find('-'), slash = value.find('/');
                c.range = value.starts_with("bytes ") && dash != value.npos && slash != value.npos &&
                          dash > 6 && slash > dash && integer(value.substr(6, dash - 6), start) &&
                          integer(value.substr(dash + 1, slash - dash - 1), end) &&
                          integer(value.substr(slash + 1), total) && start == 0 && end < total &&
                          end < sampleLimit;
                c.rangeBytes = c.range ? end + 1 : 0;
            }
        }
        return length;
    } catch (...) {
        return 0;
    }
}
size_t body(char*, size_t size, size_t count, void* user) noexcept {
    auto& c = *static_cast<Candidate*>(user);
    const auto length = size * count;
    // Redirect and error bodies never contribute measurements or consume
    // unbounded bytes.
    if ((c.status != 200 && c.status != 206) || (c.status == 206 && !c.range))
        return 0;
    if (c.status == 206 &&
        ((c.contentLength && *c.contentLength != c.rangeBytes) || length > c.rangeBytes - c.bytes))
        return 0;
    if (length && c.bytes == 0)
        c.first = Clock::now();
    c.bytes += std::min<std::uint64_t>(length, sampleLimit - c.bytes);
    if (c.bytes == sampleLimit) {
        c.capped = true;
        return 0;
    }
    return length;
}
void start(Candidate& c, CURLM* multi, Clock::time_point deadline, const Limits& limits) {
    if (!safeUrl(c.current) || (c.tls && !c.current.starts_with("https://")))
        return;
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    if (remaining <= 0)
        return;
    c.easy.reset(curl_easy_init());
    if (!c.easy)
        throw std::runtime_error("curl allocation failed");
    auto set = [&](CURLoption option, auto value) {
        if (curl_easy_setopt(c.easy.get(), option, value) != CURLE_OK)
            throw std::runtime_error("Unsupported curl option");
    };
    c.location.clear();
    c.status = 0;
    c.range = false;
    c.capped = false;
    c.bytes = 0;
    c.headerBytes = 0;
    set(CURLOPT_URL, c.current.c_str());
    set(CURLOPT_FOLLOWLOCATION, 0L);
#if LIBCURL_VERSION_NUM >= 0x075500
    set(CURLOPT_PROTOCOLS_STR, "https,http");
#else
    set(CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS | CURLPROTO_HTTP));
#endif
    set(CURLOPT_SSL_VERIFYPEER, 1L);
    set(CURLOPT_SSL_VERIFYHOST, 2L);
    set(CURLOPT_NOSIGNAL, 1L);
    set(CURLOPT_CONNECTTIMEOUT_MS, std::min(limits.connectMs, static_cast<long>(remaining)));
    set(CURLOPT_TIMEOUT_MS, static_cast<long>(remaining));
    set(CURLOPT_RANGE, "0-65535");
    set(CURLOPT_USERAGENT, "NixHarbor/0.1.0");
    set(CURLOPT_HTTP_CONTENT_DECODING, 0L);
    set(CURLOPT_HEADERFUNCTION, &headers);
    set(CURLOPT_HEADERDATA, &c);
    set(CURLOPT_WRITEFUNCTION, &body);
    set(CURLOPT_WRITEDATA, &c);
    if (c.current.starts_with("http://"))
        set(CURLOPT_PROXY, "");
    if (curl_multi_add_handle(multi, c.easy.get()) != CURLM_OK)
        throw std::runtime_error("curl multi setup failed");
    c.active = true;
}
bool redirect(Candidate& c) {
    if (c.status < 300 || c.status >= 400 || c.location.empty() || c.redirects >= 5)
        return false;
    Url url(curl_url(), curl_url_cleanup);
    if (!url || curl_url_set(url.get(), CURLUPART_URL, c.current.c_str(), 0) ||
        curl_url_set(url.get(), CURLUPART_URL, c.location.c_str(), 0))
        return false;
    c.current = urlPart(url.get(), CURLUPART_URL);
    ++c.redirects;
    return true;
}
} // namespace
// Normalize the request target for deduplication, retaining its query and path.
std::string probeEndpoint(const std::string& source) {
    if (!safeUrl(source))
        return {};
    Url url(curl_url(), curl_url_cleanup);
    if (!url || curl_url_set(url.get(), CURLUPART_URL, source.c_str(), 0))
        return {};
    curl_url_set(url.get(), CURLUPART_FRAGMENT, nullptr, 0);
    auto host = urlPart(url.get(), CURLUPART_HOST);
    std::transform(host.begin(), host.end(), host.begin(), [](unsigned char ch) { return std::tolower(ch); });
    curl_url_set(url.get(), CURLUPART_HOST, host.c_str(), 0);
    char* raw = nullptr;
    if (curl_url_get(url.get(), CURLUPART_URL, &raw, CURLU_NO_DEFAULT_PORT))
        return {};
    std::string result(raw);
    curl_free(raw);
    return result;
}
std::vector<Probe> probe(const Artifact& artifact, Region region, std::stop_token stop,
                         const Limits& limits) {
    if (stop.stop_requested())
        throw std::runtime_error("Download cancelled");
    if (limits.connectMs <= 0 || limits.probeMs <= 0)
        throw std::runtime_error("Invalid probe limits");
    const auto begin = Clock::now(), deadline = begin + std::chrono::milliseconds(limits.probeMs);
    static Global global;
    std::vector<Candidate> candidates;
    std::vector<std::string> endpoints;
    // Signed artifacts contain at most eight candidates per region.
    candidates.reserve(16);
    for (const auto& url : mirrors(artifact, region)) {
        const auto endpoint = probeEndpoint(url);
        if (!endpoint.empty() && std::find(endpoints.begin(), endpoints.end(), endpoint) != endpoints.end())
            continue;
        endpoints.push_back(endpoint);
        Candidate c;
        c.result.url = url;
        c.current = endpoint.empty() ? url : endpoint;
        c.started = begin;
        c.tls = endpoint.starts_with("https://");
        candidates.push_back(std::move(c));
        if (candidates.size() == 16)
            break;
    }
    Multi multi(curl_multi_init(), curl_multi_cleanup);
    if (!multi)
        throw std::runtime_error("curl multi allocation failed");
    // Remove easy handles before either their contexts or the multi handle die,
    // also on exceptions.
    struct Cleanup {
        CURLM* multi;
        std::vector<Candidate>& items;
        ~Cleanup() {
            for (auto& c : items)
                if (c.active)
                    curl_multi_remove_handle(multi, c.easy.get());
        }
    } cleanup{multi.get(), candidates};
    for (auto& c : candidates)
        start(c, multi.get(), deadline, limits);
    while (true) {
        if (stop.stop_requested())
            throw std::runtime_error("Download cancelled");
        if (Clock::now() >= deadline)
            break;
        int running = 0;
        if (curl_multi_perform(multi.get(), &running) != CURLM_OK)
            throw std::runtime_error("curl multi failed");
        int pending = 0;
        while (auto* message = curl_multi_info_read(multi.get(), &pending)) {
            if (message->msg != CURLMSG_DONE)
                continue;
            const auto found = std::find_if(candidates.begin(), candidates.end(), [&](const auto& c) {
                return c.easy.get() == message->easy_handle;
            });
            if (found == candidates.end())
                continue;
            auto& c = *found;
            const auto code = message->data.result;
            curl_multi_remove_handle(multi.get(), c.easy.get());
            c.active = false;
            if (redirect(c)) {
                start(c, multi.get(), deadline, limits);
                continue;
            }
            const auto now = Clock::now();
            const bool good = now <= deadline && c.bytes > 0 && (c.status == 200 || c.status == 206) &&
                              (c.status != 206 || (c.range && c.bytes == c.rangeBytes &&
                                                   (!c.contentLength || *c.contentLength == c.rangeBytes))) &&
                              (code == CURLE_OK || (c.capped && code == CURLE_WRITE_ERROR));
            if (good) {
                c.result.reachable = true;
                c.result.milliseconds =
                    std::chrono::duration_cast<std::chrono::milliseconds>(c.first - c.started).count();
                c.result.bytesPerSecond =
                    c.bytes / std::max(0.000001, std::chrono::duration<double>(now - c.started).count());
            }
        }
        if (std::none_of(candidates.begin(), candidates.end(), [](const auto& c) { return c.active; }))
            break;
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0)
            break;
        int ready = 0;
        if (curl_multi_poll(multi.get(), nullptr, 0, static_cast<int>(std::min<long long>(20, remaining)),
                            &ready) != CURLM_OK)
            throw std::runtime_error("curl multi poll failed");
    }
    if (stop.stop_requested())
        throw std::runtime_error("Download cancelled");
    std::vector<Probe> result;
    for (auto& c : candidates)
        result.push_back(std::move(c.result));
    if (region == Region::Auto)
        std::stable_sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
            if (a.reachable != b.reachable)
                return a.reachable;
            return a.milliseconds < b.milliseconds;
        });
    return result;
}
} // namespace nh::download_detail

namespace nh {
bool sameProbeEndpoint(const std::string& left, const std::string& right) {
    const auto endpoint = download_detail::probeEndpoint(left);
    return !endpoint.empty() && endpoint == download_detail::probeEndpoint(right);
}
std::vector<Probe> probeMirrors(const Artifact& artifact, Region region, std::stop_token stop) {
    return download_detail::probe(artifact, region, stop, {});
}
std::optional<Region> recommendRegion(const Artifact& artifact, const std::vector<Probe>& results) {
    struct Best {
        const Probe* value{};
        std::string endpoint;
    };
    auto best = [&](const std::vector<std::string>& sources) {
        Best result;
        for (const auto& source : sources) {
            const auto endpoint = download_detail::probeEndpoint(source);
            if (endpoint.empty())
                continue;
            for (const auto& p : results) {
                if (!p.reachable || p.milliseconds < 0 || p.milliseconds > 600000 ||
                    !std::isfinite(p.bytesPerSecond) || p.bytesPerSecond <= 0 ||
                    download_detail::probeEndpoint(p.url) != endpoint)
                    continue;
                if (!result.value || p.bytesPerSecond > result.value->bytesPerSecond ||
                    (p.bytesPerSecond == result.value->bytesPerSecond &&
                     p.milliseconds < result.value->milliseconds))
                    result = {&p, endpoint};
                break;
            }
        }
        return result;
    };
    const auto cn = best(artifact.cn), global = best(artifact.global);
    if (!cn.value && !global.value)
        return std::nullopt;
    if (!cn.value)
        return Region::Global;
    if (!global.value)
        return Region::China;
    if (cn.endpoint == global.endpoint)
        return std::nullopt;
    // A 10% speed margin or 10 ms latency margin avoids recommendations from
    // measurement noise.
    if (cn.value->bytesPerSecond > global.value->bytesPerSecond * 1.1)
        return Region::China;
    if (global.value->bytesPerSecond > cn.value->bytesPerSecond * 1.1)
        return Region::Global;
    if (cn.value->milliseconds + 10 < global.value->milliseconds)
        return Region::China;
    if (global.value->milliseconds + 10 < cn.value->milliseconds)
        return Region::Global;
    return std::nullopt;
}
} // namespace nh
