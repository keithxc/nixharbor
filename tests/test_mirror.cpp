#include "../src/core/download_internal.h"
#include "http_fixture.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <sys/file.h>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;
namespace fs = std::filesystem;
namespace d = nh::download_detail;
using nh::test::HttpFixture;
using nh::test::HttpReply;
using Clock = std::chrono::steady_clock;
namespace {
void require(bool ok, const std::string& why) {
    if (!ok)
        throw std::runtime_error(why);
}
std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    require(bool(in), "Cannot read " + path.string());
    std::string bytes{std::istreambuf_iterator<char>(in), {}};
    require(!in.bad(), "Read failed: " + path.string());
    return bytes;
}
void put(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    require(bool(out), "Write failed: " + path.string());
}
const std::string hash = "2312394bd99545d9de131c24efb781e765ac1aec243f2ed9347597a793a415e9";
const std::string prefixHash = "dc404a613fedaeb54034514bc6505f56b933caa5250299ba7d094377a51caa46";
constexpr std::size_t prefixSize = 8192;
const std::string& payload() {
    static const auto bytes = [] {
        std::string value;
        for (unsigned i = 0; i < 262144; ++i)
            value.push_back(static_cast<char>(i % 256));
        return value;
    }();
    return bytes;
}
nh::Artifact artifact(std::vector<std::string> cn, std::vector<std::string> global) {
    nh::Artifact a;
    a.sha256 = hash;
    a.size = payload().size();
    a.cn = std::move(cn);
    a.global = std::move(global);
    return a;
}
std::string pathOf(const std::string& request) {
    const auto start = request.find(' '), end = request.find(' ', start + 1);
    require(start != request.npos && end != request.npos, "Malformed fixture request");
    return request.substr(start + 1, end - start - 1);
}
void order(const std::vector<HttpFixture::Request>& log, const std::vector<std::string>& expected) {
    require(log.size() == expected.size(), "Wrong request count: got " + std::to_string(log.size()) +
                                              ", expected " + std::to_string(expected.size()));
    for (std::size_t i = 0; i < log.size(); ++i)
        require(pathOf(log[i].text) == expected[i], "Mirror order differs at request " + std::to_string(i));
}
long ms(Clock::duration duration) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
}
void bounded(Clock::duration elapsed, std::chrono::milliseconds lower,
             std::chrono::milliseconds upper, const std::string& label) {
    require(elapsed >= lower && elapsed < upper,
            label + ": elapsed " + std::to_string(ms(elapsed)) + " ms outside [" +
                std::to_string(lower.count()) + ", " + std::to_string(upper.count()) + ")");
}
void published(const fs::path& path, const fs::path& cache) {
    require(path == cache / (hash + ".blob") && read(path) == payload() && d::digestFile(path) == hash,
            "Published bytes/checksum differ from known binary payload");
    require(!fs::exists(cache / (hash + ".part")) && !fs::exists(cache / (hash + ".banned.json")),
            "Successful transport failover left partial/ban state");
}
template <class Predicate> void await(Predicate predicate, const std::string& why) {
    const auto end = Clock::now() + 2s;
    while (!predicate()) {
        require(Clock::now() < end, why);
        std::this_thread::sleep_for(2ms);
    }
}
struct FetchJob {
    std::promise<std::string> result;
    std::future<std::string> future{result.get_future()};
    std::jthread thread;
    template <class F> explicit FetchJob(F f) : thread([this, f](std::stop_token stop) {
        try {
            f(stop);
            result.set_value("unexpected success");
        } catch (const std::exception& e) {
            result.set_value(e.what());
        }
    }) {}
    // jthread requests stop and joins before the promise/future are destroyed, even on failure.
    void cancel() {
        thread.request_stop();
        require(future.wait_for(3s) == std::future_status::ready, "Cancellation did not finish promptly");
        require(future.get().find("cancelled") != std::string::npos, "Expected download cancellation");
        thread.join();
    }
};
void regionOrder() {
    auto a = artifact({"http://127.0.0.1/cn-1", "http://127.0.0.1/cn-2"},
                      {"http://127.0.0.1/global-1", "http://127.0.0.1/global-2"});
    // Duplicate URLs must not replenish the per-mirror attempt budget.
    a.cn.push_back(a.cn.front());
    a.global.push_back(a.cn.front());
    for (const auto region : {nh::Region::China, nh::Region::Global}) {
        const auto& first = region == nh::Region::China ? a.cn : a.global;
        const auto& second = region == nh::Region::China ? a.global : a.cn;
        require(d::mirrors(a, region) == std::vector<std::string>{first[0], first[1], second[0], second[1]},
                "Preferred and alternate region order or deduplication changed");
    }
}
enum class Failure { RateLimit, Unavailable, Timeout };
void benchmark(const fs::path& root, nh::Region region, Failure failure) {
    const std::string profile = region == nh::Region::China ? "Mainland" : "Global";
    const std::string kind = failure == Failure::RateLimit ? "429" :
                             failure == Failure::Unavailable ? "503" : "transfer-timeout";
    const auto cache = root / (profile + "-" + kind);
    const std::vector<std::string> preferred = region == nh::Region::China
        ? std::vector<std::string>{"/cn-1", "/cn-2"} : std::vector<std::string>{"/global-1", "/global-2"};
    const std::vector<std::string> alternate = region == nh::Region::China
        ? std::vector<std::string>{"/global-1", "/global-2"} : std::vector<std::string>{"/cn-1", "/cn-2"};
    const auto homeDelay = region == nh::Region::China ? 12ms : 8ms;
    const auto overseasDelay = region == nh::Region::China ? 70ms : 45ms;
    // A successful 256 KiB loopback response needs scheduling slack under ASan
    // and concurrent builds. Failed bodies still outlive this explicit budget.
    constexpr auto transferTimeout = 1000ms;
    HttpFixture server([&](const std::string& request) {
        const auto path = pathOf(request);
        const auto delay = std::find(preferred.begin(), preferred.end(), path) != preferred.end()
            ? homeDelay : overseasDelay;
        if (path == alternate[1])
            return HttpReply{200, payload(), {}, delay};
        if (failure != Failure::Timeout)
            return HttpReply{failure == Failure::RateLimit ? 429 : 503, "transient error", {}, delay};
        // Connection and headers succeed. Only the body stalls past transferMs.
        HttpReply reply{200, payload(), {}, delay};
        reply.pauseAfter = 0;
        reply.bodyPause = 5s;
        return reply;
    });
    auto a = artifact({server.url("/cn-1"), server.url("/cn-2")},
                      {server.url("/global-1"), server.url("/global-2")});
    a.cn.push_back(a.cn.front());
    a.global.push_back(a.cn.front());
    const d::Limits limits{1000, transferTimeout.count(), 1000, 2};
    const auto start = Clock::now();
    const auto final = d::fetch(a, region, cache, {}, {}, limits);
    const auto elapsed = Clock::now() - start;
    published(final, cache);
    const auto log = server.requestLog();
    order(log, {preferred[0], preferred[0], preferred[1], preferred[1],
                alternate[0], alternate[0], alternate[1]});
    long minimum = 100000, maximum = 0;
    for (std::size_t i = 0; i < 6; i += 2) {
        const auto gap = log[i + 1].received - log[i].received;
        const auto delay = i < 4 ? homeDelay : overseasDelay;
        // HTTP errors spend the injected header delay plus 100 ms backoff;
        // the transfer timeout already includes that delay. Allow 30 ms
        // scheduling tolerance below timeout + backoff and bound retry waits.
        bounded(gap, failure == Failure::Timeout ? transferTimeout + 70ms : 80ms + delay, 4s,
                i < 4 ? "Home retry gap" : "Overseas retry gap");
        minimum = std::min(minimum, ms(gap));
        maximum = std::max(maximum, ms(gap));
        if (failure == Failure::Timeout)
            bounded(log[i + 2].received - log[i + 1].received, transferTimeout - 30ms, 4s, "Final timeout attempt");
    }
    // Four home and three overseas responses include the final successful one.
    // Keep 60 ms tolerance below HTTP errors' three 100 ms backoffs. Failed
    // transfers retain their timeout bound; only success adds a separate delay.
    const auto injectedDelay = 4 * homeDelay + 3 * overseasDelay;
    bounded(elapsed, failure == Failure::Timeout ? 6 * transferTimeout + 240ms + overseasDelay
                                               : 240ms + injectedDelay,
            12s, "Failover benchmark");
    std::cout << "mirror " << profile << ' ' << kind << ": attempts=" << log.size()
              << " injected_home_header_delay_ms=" << homeDelay.count()
              << " injected_overseas_header_delay_ms=" << overseasDelay.count()
              << " injected_total_header_delay_ms=" << injectedDelay.count()
              << " transfer_timeout_ms=" << limits.transferMs
              << " total_ms=" << ms(elapsed) << " retry_gap_ms=" << minimum << ".." << maximum << '\n';
}
void exponentialBackoff(const fs::path& root) {
    HttpFixture server([](const std::string& request) {
        return pathOf(request) == "/busy" ? HttpReply{429, "busy"} : HttpReply{200, payload()};
    });
    const auto a = artifact({}, {server.url("/busy"), server.url("/good")});
    const auto start = Clock::now();
    const auto cache = root / "exponential";
    published(d::fetch(a, nh::Region::Global, cache, {}, {}, {100, 500, 100, 3}), cache);
    const auto elapsed = Clock::now() - start;
    const auto log = server.requestLog();
    order(log, {"/busy", "/busy", "/busy", "/good"});
    bounded(log[1].received - log[0].received, 80ms, 2s, "First backoff");
    bounded(log[2].received - log[1].received, 170ms, 2s, "Second backoff");
    bounded(elapsed, 250ms, 5s, "Exponential backoff");
    std::cout << "mirror backoff: retry_gap_ms=" << ms(log[1].received - log[0].received) << ','
              << ms(log[2].received - log[1].received) << " total_ms=" << ms(elapsed) << '\n';
}
HttpReply suffix() {
    return {206, payload().substr(prefixSize),
            {"Content-Range: bytes " + std::to_string(prefixSize) + "-" +
             std::to_string(payload().size() - 1) + "/" + std::to_string(payload().size())}};
}
void resumeAcrossMirrors(const fs::path& root, nh::Region region) {
    const auto cache = root / (region == nh::Region::China ? "resume-Mainland" : "resume-Global");
    const auto partial = cache / (hash + ".part");
    std::atomic<bool> checkedPrefix{false};
    HttpFixture first([](const auto&) {
        return HttpReply{200, payload().substr(0, prefixSize), {}, {},
                         static_cast<long long>(payload().size())};
    });
    HttpFixture second([&](const std::string& request) {
        require(request.find("Range: bytes=8192-\r\n") != request.npos, "Missing exact resume Range");
        require(read(partial) == payload().substr(0, prefixSize) && d::digestFile(partial) == prefixHash,
                "On-disk prefix was damaged before failover resume");
        require(!fs::exists(cache / (hash + ".blob")), "Blob published before checksum verification");
        checkedPrefix = true;
        return suffix();
    });
    const auto a = region == nh::Region::China ? artifact({first.url()}, {second.url()})
                                               : artifact({second.url()}, {first.url()});
    published(d::fetch(a, region, cache, {}, {}, {100, 500, 100, 1}), cache);
    require(checkedPrefix && first.requests().size() == 1 && second.requests().size() == 1,
            "Failover must resume once on the alternate region");
    require(first.requests()[0].find("Range:") == std::string::npos, "Fresh transfer unexpectedly resumed");
}
void cancelledCache(const fs::path& root) {
    const auto cache = root / "concurrent-cancel";
    fs::create_directories(cache);
    const auto partial = cache / (hash + ".part");
    const auto sentinel = cache / "unrelated.keep";
    put(sentinel, "untouched");
    std::atomic<bool> prefixReceived{false}, waiterEntered{false};
    HttpFixture server([](const std::string& request) {
        if (request.find("Range: bytes=8192-\r\n") != request.npos)
            return suffix();
        HttpReply reply{200, payload()};
        reply.pauseAfter = prefixSize;
        reply.bodyPause = 10s;
        return reply;
    });
    const auto a = artifact({}, {server.url()});
    const d::Limits limits{100, 3000, 100, 2};
    FetchJob active([&](std::stop_token stop) {
        d::fetch(a, nh::Region::Global, cache, stop, [&](auto done, auto) {
            if (done == prefixSize)
                prefixReceived = true;
        }, limits);
    });
    await([&] { return prefixReceived.load(); }, "Active transfer never wrote its prefix");
    FetchJob waiting([&](std::stop_token stop) {
        waiterEntered = true;
        d::fetch(a, nh::Region::Global, cache, stop, {}, limits);
    });
    await([&] { return waiterEntered.load(); }, "Waiting fetch did not start");
    require(waiting.future.wait_for(60ms) == std::future_status::timeout, "Second fetch did not wait for lock");
    require(server.requests().size() == 1, "Waiting fetch performed network I/O");
    auto start = Clock::now();
    waiting.cancel();
    const auto waitingTime = Clock::now() - start;
    require(active.future.wait_for(0ms) == std::future_status::timeout, "Cancelling waiter affected active fetch");
    require(read(partial) == payload().substr(0, prefixSize), "Cancelling waiter changed active prefix");
    start = Clock::now();
    active.cancel();
    const auto activeTime = Clock::now() - start;
    bounded(waitingTime, 0ms, 1500ms, "Waiting cancellation");
    bounded(activeTime, 0ms, 2500ms, "Active cancellation");
    require(server.requests().size() == 1 && !fs::exists(cache / (hash + ".blob")) &&
                d::digestFile(partial) == prefixHash && read(partial) == payload().substr(0, prefixSize),
            "Cancellation must retain only the verified resumable prefix, with no blob");
    // Inspect the real OS lock independently of the following successful fetch.
    const int fd = ::open((cache / (hash + ".lock")).c_str(), O_RDWR | O_CLOEXEC);
    require(fd >= 0, "Missing cache lock file");
    const auto unlocked = ::flock(fd, LOCK_EX | LOCK_NB) == 0;
    ::close(fd);
    require(unlocked, "Cancelled fetch retained its cache lock");
    std::set<std::string> files;
    for (const auto& entry : fs::directory_iterator(cache))
        files.insert(entry.path().filename().string());
    require(files == std::set<std::string>{hash + ".part", hash + ".lock", "unrelated.keep"} &&
                read(sentinel) == "untouched", "Cancellation left side effects or changed unrelated data");
    published(d::fetch(a, nh::Region::Global, cache, {}, {}, limits), cache);
    require(server.requests().size() == 2 &&
                server.requests()[1].find("Range: bytes=8192-\r\n") != std::string::npos &&
                read(sentinel) == "untouched", "Clean resume after cancellation did not use preserved prefix");
    const auto count = server.requests().size();
    published(d::fetch(a, nh::Region::Global, cache, {}, {}, limits), cache);
    require(server.requests().size() == count, "Verified cache reuse caused network side effects");
    std::cout << "mirror cancellation: waiter_ms=" << ms(waitingTime) << " active_ms=" << ms(activeTime)
              << " preserved_bytes=" << prefixSize << " clean_resume=verified\n";
}
#include "test_mirror_probe.h"
} // namespace
int main() {
    try {
        regionOrder();
        mirrorProbeTests();
        const auto* tests = std::getenv("MYGIT_TESTS_DIR");
        require(tests && *tests, "MYGIT_TESTS_DIR required");
        const auto root = fs::path(tests) / ("mirror-unit-" + std::to_string(::getpid()) + "-" +
                                           std::to_string(Clock::now().time_since_epoch().count()));
        fs::create_directories(root);
        try {
            for (const auto region : {nh::Region::China, nh::Region::Global}) {
                for (const auto failure : {Failure::RateLimit, Failure::Unavailable, Failure::Timeout})
                    benchmark(root, region, failure);
                resumeAcrossMirrors(root, region);
            }
            exponentialBackoff(root);
            cancelledCache(root);
        } catch (...) {
            std::cerr << "Test files retained: " << root << '\n';
            throw;
        }
        fs::remove_all(root);
        std::cout << "mirror loopback benchmarks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
