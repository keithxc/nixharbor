#include "../src/core/download_internal.h"
#include "http_fixture.h"
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
namespace fs = std::filesystem;
using nh::test::HttpFixture;
using nh::test::HttpReply;
using namespace nh::download_detail;
namespace {
void require(bool ok, const std::string& why) {
    if (!ok)
        throw std::runtime_error(why);
}
template <class F> std::string fails(F f) {
    try {
        f();
    } catch (const std::exception& e) {
        return e.what();
    }
    throw std::runtime_error("Expected failure");
}
void put(const fs::path& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary);
    out << value;
    out.close();
    require(bool(out), "Cannot write test file: " + path.string());
}
std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    require(bool(in), "Cannot open test file: " + path.string());
    std::string result{std::istreambuf_iterator<char>(in), {}};
    require(!in.bad(), "Cannot read test file: " + path.string());
    return result;
}
const std::string body = "hello";
const std::string hash = "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824";
nh::Artifact artifact(const std::string& url) {
    nh::Artifact a;
    a.sha256 = hash;
    a.size = 5;
    a.global = {url};
    return a;
}
Limits quick{200, 700, 300, 3};
void mixedSourceRetries(const fs::path& root) {
    auto oneAttempt = quick;
    oneAttempt.attempts = 1;
    // Exercise both normal completion and a framing failure after every byte arrived.
    for (bool framingError : {false, true}) {
        for (int outcome = 0; outcome < 3; ++outcome) {
            const auto cache =
                root / ("mixed-" + std::to_string(framingError) + "-" + std::to_string(outcome));
            HttpFixture sourceA([](const auto&) { return HttpReply{200, "xx", {}, {}, 5}; });
            HttpFixture sourceB([&](const std::string& request) {
                if (request.find("Range: bytes=2-") != request.npos)
                    return HttpReply{206, "llo", {"Content-Range: bytes 2-4/5"}, {}, framingError ? 4 : 3};
                if (outcome == 2)
                    return HttpReply{503, "unavailable"};
                return HttpReply{200, outcome == 0 ? body : "jello", {}, {}, framingError ? 6 : 5};
            });
            auto a = artifact(sourceA.url());
            a.global.push_back(sourceB.url());
            if (outcome == 0) {
                require(read(fetch(a, nh::Region::Global, cache, {}, {}, oneAttempt)) == body,
                        "last eligible mirror gets a complete retry after mixed-source mismatch");
            } else {
                const auto error = fails([&] { fetch(a, nh::Region::Global, cache, {}, {}, oneAttempt); });
                require(error.find(outcome == 1 ? "SHA-256 mismatch" : "HTTP 503") != error.npos,
                        "complete retry reports definitive mismatch or transport failure");
                require(!fs::exists(cache / (hash + ".blob")), "failed complete retry is never finalized");
            }
            const auto requests = sourceB.requests();
            require(sourceA.requests().size() == 1 && requests.size() == 2,
                    "one normal attempt per mirror plus exactly one independent complete retry");
            require(requests[0].find("Range: bytes=2-") != std::string::npos &&
                        requests[1].find("Range:") == std::string::npos,
                    "mixed-source retry starts from zero on the same mirror");
            const auto banPath = cache / (hash + ".banned.json");
            if (outcome == 1) {
                require(nlohmann::json::parse(read(banPath)) == nlohmann::json{{"urls", {sourceB.url()}}},
                        "only definitively corrupt complete-copy mirror is banned");
            } else {
                require(!fs::exists(banPath),
                        "mixed-source or transport failure must not persist a mirror ban");
            }
        }
    }
    const auto cache = root / "mixed-existing-ban";
    fs::create_directories(cache);
    HttpFixture bannedA([](const auto&) { return HttpReply{200, "jello"}; });
    HttpFixture goodB([](const std::string& request) {
        if (request.find("Range: bytes=2-") != request.npos)
            return HttpReply{206, "llo", {"Content-Range: bytes 2-4/5"}};
        return HttpReply{200, body};
    });
    const auto banPath = cache / (hash + ".banned.json");
    const auto originalBans = nlohmann::json{{"urls", {bannedA.url()}}}.dump();
    put(banPath, originalBans);
    put(cache / (hash + ".part"), "xx");
    auto a = artifact(bannedA.url());
    a.global.push_back(goodB.url());
    require(read(fetch(a, nh::Region::Global, cache, {}, {}, oneAttempt)) == body,
            "only remaining good mirror recovers an untrusted partial");
    require(read(banPath) == originalBans && bannedA.requests().empty() && goodB.requests().size() == 2,
            "existing ban data is preserved without banning the remaining good mirror");

    const auto repeatedCache = root / "mixed-repeated-mismatch";
    fs::create_directories(repeatedCache);
    put(repeatedCache / (hash + ".part"), "xx");
    HttpFixture repeated([](const std::string& request) {
        if (request.find("Range: bytes=2-") != request.npos)
            return HttpReply{206, "llo", {"Content-Range: bytes 2-4/5"}};
        return HttpReply{200, "xx", {}, {}, 5};
    });
    const auto error =
        fails([&] { fetch(artifact(repeated.url()), nh::Region::Global, repeatedCache, {}, {}, quick); });
    require(error.find("All download mirrors failed") != error.npos &&
                repeated.requests().size() == quick.attempts + 1,
            "repeated resumed mismatches cannot replenish the independent retry budget");
    require(!fs::exists(repeatedCache / (hash + ".banned.json")),
            "no ban without a definitive complete-copy mismatch");
}
void run(const fs::path& root, bool offline) {
    auto cache = [&](const std::string& name) {
        auto p = root / name;
        fs::create_directories(p);
        return p;
    };
    require(diskBudget(100, 40, 59).deficit == 1, "remaining bytes deficit");
    require(diskBudget(100, 40, 60).remaining == 60 && diskBudget(100, 40, 60).deficit == 0,
            "exact capacity");
    require(diskBudget(100, 200, 0).remaining == 0, "partial clamp");
    require(diskBudget(UINT64_MAX, 1, 1).deficit == UINT64_MAX - 2, "disk math overflow");
    require(diskDeficitMessage(1537).find("1537 more bytes (1.50 KiB)") != std::string::npos,
            "precise readable deficit");
    require(!safeUrl("http://example.com/a") && !safeUrl("file:///tmp/a") && !safeUrl("https://u:p@host/a"),
            "unsafe protocols/auth");
    require(safeUrl("http://[::1]/a") && safeUrl("https://example.com/a"), "safe protocols");
    auto huge = artifact("http://127.0.0.1:1/");
    huge.size = INT64_MAX;
    auto diskCache = cache("disk-preflight");
    put(diskCache / (hash + ".part"), "he");
    const auto error = fails([&] { fetch(huge, nh::Region::Global, diskCache, {}, {}, quick); });
    const std::string prefix = "Insufficient disk space: need ";
    require(error.starts_with(prefix), "real preflight rejects the download before connecting");
    const auto reported = std::stoull(error.substr(prefix.size()));
    // Concurrent writers may change available space between two filesystem queries.
    // The volume capacity bounds the actual measurement, while diskBudget above tests the exact math.
    require(reported >= diskBudget(huge.size, 2, fs::space(diskCache).capacity).deficit &&
                reported <= huge.size - 2 && error == diskDeficitMessage(reported) &&
                read(diskCache / (hash + ".part")) == "he",
            "real preflight reports a valid byte deficit and preserves the partial");
    auto offlineCache = cache("offline-cache");
    auto cached = offlineCache / (hash + ".blob");
    put(cached, body);
    require(digestFile(cached) == hash, "known SHA-256 vector");
    auto cachedArtifact = artifact("file:///invalid");
    require(fetch(cachedArtifact, nh::Region::Global, offlineCache, {}, {}, quick) == cached,
            "offline verified cache");
    auto partialCache = cache("complete-partial");
    put(partialCache / (hash + ".part"), body);
    require(read(fetch(cachedArtifact, nh::Region::Global, partialCache, {}, {}, quick)) == body,
            "complete partial is verified and promoted");
    if (offline)
        return;
    mixedSourceRetries(root);
    HttpFixture good([](const auto&) { return HttpReply{200, body}; });
    auto a = artifact(good.url());
    unsigned progressCalls = 0;
    auto p = fetch(
        a, nh::Region::Global, cache("success"), {},
        [&](auto done, auto total) {
            require(done <= total && total == 5, "progress bounds");
            ++progressCalls;
        },
        quick);
    require(read(p) == body && progressCalls > 0, "download writes verified content");
    auto count = good.requests().size();
    require(nh::download(a, nh::Region::Global, cache("success"), {}) == p && good.requests().size() == count,
            "verified cache reuse");
    put(p, "wrong");
    require(read(fetch(a, nh::Region::Global, cache("success"), {}, {}, quick)) == body,
            "corrupted cache revalidated");
    HttpFixture bad([](const auto&) { return HttpReply{200, "jello"}; });
    auto withFallback = artifact(bad.url());
    withFallback.global.push_back(good.url());
    auto banCache = cache("ban");
    require(read(fetch(withFallback, nh::Region::Global, banCache, {}, {}, quick)) == body,
            "digest failover");
    require(fs::exists(banCache / (hash + ".banned.json")), "persistent ban exists");
    require(!fs::exists(banCache / "state.json"), "ban is independent state");
    auto badRequests = bad.requests().size();
    fs::remove(banCache / (hash + ".blob"));
    fetch(withFallback, nh::Region::Global, banCache, {}, {}, quick);
    require(bad.requests().size() == badRequests, "persistent digest ban respected");
    auto different = artifact(bad.url());
    different.size = 5;
    auto temp = root / "different-content";
    put(temp, "jello");
    different.sha256 = digestFile(temp);
    require(read(fetch(different, nh::Region::Global, banCache, {}, {}, quick)) == "jello",
            "bans scoped by digest");
    HttpFixture shortBody([](const auto&) { return HttpReply{200, "hi"}; });
    auto shortCache = cache("short");
    require(fails([&] {
                fetch(artifact(shortBody.url()), nh::Region::Global, shortCache, {}, {}, quick);
            }).find("length") != std::string::npos,
            "short exact size rejected");
    require(!fs::exists(shortCache / (hash + ".blob")), "short response never finalized");
    HttpFixture oversized([](const auto&) { return HttpReply{200, "hello extra"}; });
    require(fails([&] {
                fetch(artifact(oversized.url()), nh::Region::Global, cache("oversized"), {}, {}, quick);
            }).find("exceeds") != std::string::npos,
            "oversize rejected");
    HttpFixture unavailable([](const auto&) { return HttpReply{503, "unavailable"}; });
    auto fallback = artifact(unavailable.url());
    fallback.global.push_back(good.url());
    require(read(fetch(fallback, nh::Region::Global, cache("fallback"), {}, {}, quick)) == body,
            "HTTP failure retries/failover");
    require(fails([&] {
                fetch(artifact(unavailable.url()), nh::Region::Global, cache("all-fail"), {}, {}, quick);
            }).find("All download mirrors failed") != std::string::npos,
            "all fail error");
    HttpFixture resume([](const std::string& request) {
        if (request.find("Range: bytes=2-") != request.npos)
            return HttpReply{206, "llo", {"Content-Range: bytes 2-4/5"}};
        return HttpReply{200, "he", {}, {}, 5};
    });
    auto resumeCache = cache("resume");
    require(read(fetch(artifact(resume.url()), nh::Region::Global, resumeCache, {}, {}, quick)) == body,
            "disconnect resumed");
    auto requests = resume.requests();
    require(requests.size() == 2 && requests[1].find("Range: bytes=2-") != std::string::npos,
            "range starts at persisted byte count");
    auto corruptPartial = cache("corrupt-partial");
    put(corruptPartial / (hash + ".part"), "xx");
    HttpFixture rangeGood([](const std::string& request) {
        if (request.find("Range: bytes=2-") != request.npos)
            return HttpReply{206, "llo", {"Content-Range: bytes 2-4/5"}};
        return HttpReply{200, body};
    });
    require(read(fetch(artifact(rangeGood.url()), nh::Region::Global, corruptPartial, {}, {}, quick)) == body,
            "corrupt old partial retries full copy");
    require(!fs::exists(corruptPartial / (hash + ".banned.json")),
            "corrupt partial does not ban healthy mirror");
    HttpFixture wrongRange([](const std::string& request) {
        if (request.find("Range:") != request.npos)
            return HttpReply{206, "llo", {"Content-Range: bytes 1-3/5"}};
        return HttpReply{200, body};
    });
    auto wrongCache = cache("wrong-range");
    put(wrongCache / (hash + ".part"), "he");
    require(read(fetch(artifact(wrongRange.url()), nh::Region::Global, wrongCache, {}, {}, quick)) == body,
            "wrong range restarts safely");
    require(wrongRange.requests().size() == 2 && wrongRange.requests()[1].find("Range:") == std::string::npos,
            "wrong range retries without range");
    auto ignoredCache = cache("ignored-range");
    put(ignoredCache / (hash + ".part"), "he");
    require(read(fetch(a, nh::Region::Global, ignoredCache, {}, {}, quick)) == body, "range ignored restart");
    HttpFixture range416([](const std::string& request) {
        if (request.find("Range:") != request.npos)
            return HttpReply{416, ""};
        return HttpReply{200, body};
    });
    auto rangeCache = cache("range416");
    put(rangeCache / (hash + ".part"), "he");
    require(read(fetch(artifact(range416.url()), nh::Region::Global, rangeCache, {}, {}, quick)) == body,
            "416 restarts");
    HttpFixture delay([](const auto&) { return HttpReply{200, body, {}, 400ms}; });
    auto timeoutLimits = quick;
    timeoutLimits.transferMs = 80;
    timeoutLimits.attempts = 1;
    auto start = std::chrono::steady_clock::now();
    require(fails([&] {
                fetch(artifact(delay.url()), nh::Region::Global, cache("timeout"), {}, {}, timeoutLimits);
            }).find("All download mirrors failed") != std::string::npos,
            "timeout failure");
    require(std::chrono::steady_clock::now() - start < 500ms, "timeout bounded");
    std::stop_source cancelled;
    cancelled.request_stop();
    require(fails([&] {
                fetch(a, nh::Region::Global, cache("pre-cancel"), cancelled.get_token(), {}, quick);
            }).find("cancelled") != std::string::npos,
            "pre-cancel");
    std::stop_source midCancel;
    auto cancelCache = cache("mid-cancel");
    require(fails([&] {
                fetch(
                    a, nh::Region::Global, cancelCache, midCancel.get_token(),
                    [&](auto, auto) { midCancel.request_stop(); }, quick);
            }).find("cancelled") != std::string::npos,
            "midstream cancellation");
    require(fs::exists(cancelCache / (hash + ".part")) && !fs::exists(cancelCache / (hash + ".blob")),
            "cancel preserves partial");
    HttpFixture stall([](const auto&) { return HttpReply{200, body, {}, 1500ms}; });
    std::stop_source stallCancel;
    std::jthread trigger([&] {
        std::this_thread::sleep_for(50ms);
        stallCancel.request_stop();
    });
    auto cancelLimits = quick;
    cancelLimits.transferMs = 3000;
    start = std::chrono::steady_clock::now();
    require(fails([&] {
                fetch(artifact(stall.url()), nh::Region::Global, cache("stall-cancel"),
                      stallCancel.get_token(), {}, cancelLimits);
            }).find("cancelled") != std::string::npos,
            "stalled transfer cancellation");
    require(std::chrono::steady_clock::now() - start < 1300ms, "stalled cancellation bounded");
    auto probes = probe(a, nh::Region::Global, {}, quick);
    require(probes.size() == 1 && probes[0].reachable && probes[0].bytesPerSecond > 0, "real speed probe");
    HttpFixture slower([](const auto&) { return HttpReply{200, body, {}, 100ms}; });
    auto autoArtifact = artifact(slower.url());
    autoArtifact.cn.push_back(good.url());
    probes = probe(autoArtifact, nh::Region::Auto, {}, quick);
    require(probes[0].url == good.url() && probes[1].milliseconds >= 75, "latency based auto ordering");
    require(mirrors(autoArtifact, nh::Region::China).front() == good.url(),
            "China preference independent of language");
    require(mirrors(autoArtifact, nh::Region::Global).front() == slower.url(), "global preference");
    require(read(fetch(autoArtifact, nh::Region::Auto, cache("auto"), {}, {}, quick)) == body,
            "auto download");
    HttpFixture redirect(
        [&](const auto&) { return HttpReply{302, "redirect", {"Location: " + good.url()}}; });
    require(read(fetch(artifact(redirect.url()), nh::Region::Global, cache("redirect"), {}, {}, quick)) ==
                body,
            "safe loopback redirect");
    HttpFixture unsafeRedirect(
        [](const auto&) { return HttpReply{302, "", {"Location: file:///etc/passwd"}}; });
    require(fails([&] {
                fetch(artifact(unsafeRedirect.url()), nh::Region::Global, cache("unsafe-redirect"), {}, {},
                      quick);
            }).find("Unsafe") != std::string::npos,
            "unsafe redirect denied");
    auto invalid = a;
    invalid.sha256 = "../bad";
    fails([&] { fetch(invalid, nh::Region::Global, cache("invalid"), {}, {}, quick); });
    auto emptyMirrors = a;
    emptyMirrors.global.clear();
    fails([&] { fetch(emptyMirrors, nh::Region::Auto, cache("no-mirrors"), {}, {}, quick); });
    auto symlinkCache = cache("symlink");
    fs::create_symlink(root / "different-content", symlinkCache / (hash + ".part"));
    fails([&] { fetch(a, nh::Region::Global, symlinkCache, {}, {}, quick); });
    require(read(root / "different-content") == "jello", "symlink target unchanged");
}
} // namespace
int main(int argc, char** argv) {
    try {
        auto* tests = std::getenv("MYGIT_TESTS_DIR");
        if (!tests || !*tests)
            throw std::runtime_error("MYGIT_TESTS_DIR required");
        auto root =
            fs::path(tests) /
            ("download-unit-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root);
        try {
            run(root, argc == 2 && std::string(argv[1]) == "--offline");
        } catch (...) {
            std::cerr << "Test files retained: " << root << '\n';
            throw;
        }
        fs::remove_all(root);
        std::cout << (argc == 2 ? "download offline checks passed\n" : "download tests passed\n");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
