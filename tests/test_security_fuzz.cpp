#include "core/catalog_internal.h"
#include "core/download_internal.h"
#include "core/store_internal.h"
#include "http_fixture.h"
#include <openssl/evp.h>
#include <array>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <future>
#include <mutex>
#include <condition_variable>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using J = nlohmann::json;
using namespace std::chrono;
namespace {
int checks = 0;
void check(bool good, const char* message) {
    ++checks;
    if (!good)
        throw std::runtime_error(message);
}
template<class F> void rejects(F action) {
    bool failed = false;
    try { action(); } catch (const std::exception&) { failed = true; }
    check(failed, "Invalid synthetic input accepted");
}
void put(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    check(bool(out), "Fixture write failed");
}
std::string get(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    check(bool(in), "Fixture read failed");
    return {std::istreambuf_iterator<char>(in), {}};
}
struct Fixture {
    fs::path root;
    Fixture() {
        const auto* base = std::getenv("MYGIT_TESTS_DIR");
        check(base && *base, "Isolated output directory required");
        root = fs::canonical(base) / ("security-properties-" + nh::store_detail::nonce());
        nh::store_detail::safeDir(root);
    }
    ~Fixture() { std::error_code ec; fs::remove_all(root, ec); }
    fs::path dir(const std::string& name) {
        auto p = root / name;
        nh::store_detail::safeDir(p);
        return p;
    }
};
// Fixed synthetic seed makes signing and mutation cases reproducible. Never used
// by production, and never matches the shipped public trust anchor.
struct SigningKey {
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{nullptr, EVP_PKEY_free};
    nh::catalog_detail::PublicKey pub{};
    SigningKey() {
        std::array<unsigned char, 32> seed{};
        for (std::size_t i = 0; i < seed.size(); ++i)
            seed[i] = static_cast<unsigned char>(i + 1);
        key.reset(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed.data(), seed.size()));
        auto length = pub.size();
        check(key && EVP_PKEY_get_raw_public_key(key.get(), pub.data(), &length) == 1, "Synthetic key");
    }
    std::string sign(const std::string& bytes) {
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        check(ctx && EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) == 1, "Sign init");
        std::string signature(64, '\0');
        std::size_t length = signature.size();
        check(EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(signature.data()), &length,
                            reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()) == 1,
              "Synthetic signing");
        return signature;
    }
};
J catalog() {
    const auto source = "https://raw.githubusercontent.com/NixOS/nixpkgs/" +
                        std::string(nh::catalog_detail::recipeRevision) + "/pkgs/by-name/vl/vlc/package.nix";
    return {{"schemaVersion", 1u}, {"catalogVersion", 7u},
            {"issuedAt", "2026-12-10T00:00:00Z"}, {"expiresAt", "2026-12-20T00:00:00Z"},
            {"nixpkgsRevision", nh::catalog_detail::recipeRevision},
            {"apps", J::array({{{"appId", "vlc"}, {"nameEn", "VLC"}, {"nameZh", "播放器"},
                {"publisher", "Synthetic test"}, {"version", "1.0.0"}, {"category", "media"},
                {"license", "GPL"}, {"redistribution", "Synthetic fixture only"},
                {"lastVerifiedDate", "2026-12-10"}, {"aliases", J::array()}, {"requiresConsent", false},
                {"artifacts", J::array({{{"arch", "x86_64-linux"}, {"recipeType", "nixpkgs-attr"},
                    {"sha256", std::string(64, '1')}, {"size", 5u}, {"cn", J::array()},
                    {"global", J::array({source})}}})}}})}};
}
void catalogProperties(Fixture& f) {
    SigningKey key;
    auto data = f.dir("catalog-data"), state = f.dir("catalog-state");
    const auto now = sys_days{year{2026}/12/11};
    auto base = catalog();
    auto save = [&](const std::string& bytes, const std::string& signature) {
        put(data / "sample-catalog.json", bytes);
        put(data / "sample-catalog.json.sig", signature);
    };
    auto load = [&](nh::catalog_detail::PublicKey pub, auto time) {
        return nh::catalog_detail::load(data, state, pub, time);
    };
    const auto bytes = base.dump(), signature = key.sign(bytes);
    save(bytes, signature);
    check(load(key.pub, now).version == 7, "Synthetic signed catalog must load");
    const auto prior = get(state / "catalog-state.json");
    auto unchanged = [&] { check(get(state / "catalog-state.json") == prior, "Rejection changed state"); };
    for (std::size_t i = 0; i < signature.size(); ++i) {
        auto changed = signature;
        changed[i] ^= static_cast<char>(1u << (i % 8));
        save(bytes, changed);
        rejects([&] { load(key.pub, now); });
        unchanged();
    }
    for (std::size_t size : {0u, 1u, 63u, 65u, 128u}) {
        save(bytes, std::string(size, 's'));
        rejects([&] { load(key.pub, now); });
        unchanged();
    }
    for (std::size_t i = 0; i < bytes.size(); i += 37) {
        auto changed = bytes;
        changed[i] ^= 1;
        save(changed, signature);
        rejects([&] { load(key.pub, now); });
        unchanged();
    }
    save(bytes, signature);
    auto other = key.pub;
    other[0] ^= 1;
    rejects([&] { load(other, now); }); // Wrong trust key identity is rejected.
    rejects([&] { load(key.pub, now - seconds{1}); }); // Persisted clock rollback.
    unchanged();
    std::vector<J> invalid;
    auto mutate = [&](auto change) { auto value = base; change(value); invalid.push_back(value); };
    mutate([](J& j) { j["catalogVersion"] = 6u; });
    mutate([](J& j) { j["apps"][0]["nameEn"] = "Changed same version"; });
    mutate([](J& j) { j["issuedAt"] = "2026-12-12T00:00:00Z"; });
    mutate([](J& j) { j["expiresAt"] = "2026-12-11T00:00:00Z"; });
    mutate([](J& j) { j["keyId"] = "unknown"; }); // Unknown schema keys cannot select a trust key.
    mutate([](J& j) { j["apps"][0]["appId"] = "../synthetic"; });
    mutate([](J& j) { j["apps"][0]["artifacts"][0]["recipeType"] = "../recipe"; });
    mutate([](J& j) { j["apps"][0]["artifacts"][0]["size"] = 0u; });
    mutate([](J& j) { j["apps"][0]["artifacts"][0]["sha256"] = std::string(64, '0'); });
    mutate([](J& j) { j["apps"][0]["artifacts"][0]["global"] = {"https://example.invalid/test"}; });
    mutate([](J& j) { j["apps"].push_back(j["apps"][0]); });
    for (const auto& value : invalid) {
        const auto changed = value.dump();
        save(changed, key.sign(changed));
        rejects([&] { load(key.pub, now); });
        unchanged();
    }
    const auto duplicate = std::string("{\"schemaVersion\":1,") + bytes.substr(1);
    save(duplicate, key.sign(duplicate));
    rejects([&] { load(key.pub, now); });
    unchanged();
    save(bytes, signature);
    const auto outside = f.dir("catalog-outside");
    put(outside / "sentinel", "keep");
    fs::remove(data / "sample-catalog.json.sig");
    fs::create_symlink(outside / "sentinel", data / "sample-catalog.json.sig");
    rejects([&] { load(key.pub, now); });
    check(get(outside / "sentinel") == "keep", "Signature symlink changed sentinel");
    unchanged();
}
void stateProperties(Fixture& f) {
    namespace s = nh::store_detail;
    const auto state = f.dir("store-state"), menu = f.dir("menu");
    f.dir("store-state/roots");
    auto root = state / "roots/vlc-synthetic";
    const auto baseline = J{{"schema", 1}, {"transaction", "committed"}, {"apps", {
        {"vlc", {{"version", "1.0.0"}, {"recipe", "nixpkgs-attr"}, {"root", root.string()}}}}}};
    const auto launcher = s::desktopEntry("vlc", root);
    put(state / "installed.json", baseline.dump());
    put(menu / "nixharbor-vlc.desktop", launcher);
    const auto sentinel = f.root / "sentinel";
    put(sentinel, "keep");
    std::vector<J> manifests;
    auto mutate = [&](auto change) { auto value = baseline; change(value); manifests.push_back(value); };
    mutate([&](J& j) { j["apps"]["vlc"]["root"] = sentinel.string(); });
    mutate([&](J& j) { j["apps"]["vlc"]["root"] = (state / "roots/vlc-../outside").string(); });
    mutate([](J& j) { j["apps"]["vlc"]["root"] = std::string("/invalid\0root", 13); });
    mutate([](J& j) { j["apps"]["vlc"]["recipe"] = "../recipe"; });
    mutate([](J& j) { j["transaction"] = J::object(); });
    mutate([](J& j) { j["apps"]["unknown"] = j["apps"]["vlc"]; });
    for (const auto& value : manifests) {
        put(state / "installed.json", value.dump());
        rejects([&] { s::manifest(state); });
        check(get(state / "installed.json") == value.dump(), "Invalid manifest rewritten");
        check(get(sentinel) == "keep", "Manifest escaped containment");
    }
    put(state / "installed.json", baseline.dump());
    const auto journal = J{{"id", "vlc"}, {"transaction", "pending"}, {"desktop", launcher}};
    std::vector<J> journals;
    auto changeJournal = [&](auto change) { auto j = journal; change(j); journals.push_back(j); };
    changeJournal([](J& j) { j["id"] = "../synthetic"; });
    changeJournal([&](J& j) { j["previousRoot"] = sentinel.string(); });
    changeJournal([](J& j) { j["desktop"] = 42; });
    changeJournal([](J& j) { j["desktop"] = "invalid launcher"; });
    changeJournal([](J& j) { j["transaction"] = J::array(); });
    changeJournal([](J& j) { j["unexpected"] = true; });
    for (const auto& value : journals) {
        put(state / "transaction.json", value.dump());
        rejects([&] { s::recover(state, menu); });
        check(get(state / "transaction.json") == value.dump(), "Invalid journal consumed");
        check(get(state / "installed.json") == baseline.dump(), "Recovery changed manifest");
        check(get(menu / "nixharbor-vlc.desktop") == launcher, "Recovery changed launcher");
        check(get(sentinel) == "keep", "Recovery touched sentinel");
    }
    fs::remove(state / "transaction.json");
    // Missing launchers can be repaired; a failed transaction restores absence.
    fs::remove(menu / "nixharbor-vlc.desktop");
    nh::store_detail::Hooks fault;
    fault.checkpoint = [](const std::string& stage) {
        if (stage == "desktop-written")
            throw std::runtime_error("Synthetic transaction failure");
    };
    rejects([&] { s::transact(state, menu, baseline, "vlc", &launcher, fault); });
    check(!fs::exists(menu / "nixharbor-vlc.desktop"), "Rollback did not preserve missing launcher");
    check(!fs::exists(state / "transaction.json"), "Missing launcher rollback left journal");
    s::transact(state, menu, baseline, "vlc", &launcher, {});
    check(get(menu / "nixharbor-vlc.desktop") == launcher, "Missing launcher was not repaired");
    const auto committed = get(state / "installed.json");
    put(menu / "nixharbor-vlc.desktop", "foreign launcher");
    rejects([&] { s::transact(state, menu, s::manifest(state), "vlc", &launcher, {}); });
    check(get(menu / "nixharbor-vlc.desktop") == "foreign launcher", "Conflicting launcher overwritten");
    check(get(state / "installed.json") == committed && !fs::exists(state / "transaction.json"),
          "Conflicting launcher changed manifest or created journal");
    fs::remove(state / "installed.json");
    fs::create_symlink(f.root / "missing", state / "installed.json");
    rejects([&] { s::manifest(state); });
    fs::remove(state / "installed.json");
    fs::create_hard_link(sentinel, state / "installed.json");
    rejects([&] { s::manifest(state); });
    rejects([&] { s::atomicWrite(state / "installed.json", "new"); });
    check(get(sentinel) == "keep", "State hardlink changed sentinel");
    const auto pipe = state / "pipe";
    check(mkfifo(pipe.c_str(), 0600) == 0, "FIFO fixture");
    rejects([&] { s::read(pipe); }); // Must reject immediately, never wait on FIFO.
    for (const auto& id : {"../vlc", "vlc/child", "", "unknown"})
        rejects([&] { s::desktopEntry(id, root); });
}
void concurrentCancelRetry(Fixture& f) {
    namespace d = nh::download_detail;
    using nh::test::HttpFixture;
    using nh::test::HttpReply;
    const std::string body(256 * 1024, 'x');
    const auto source = f.root / "concurrent-source";
    put(source, body);
    nh::Artifact a;
    a.sha256 = d::digestFile(source);
    a.size = body.size();
    HttpFixture server([&](const std::string& request) {
        const auto range = request.find("Range: bytes=");
        if (range != std::string::npos) {
            const auto start = std::stoull(request.substr(range + 13));
            return HttpReply{206, body.substr(start), {"Content-Range: bytes " +
                std::to_string(start) + "-" + std::to_string(body.size() - 1) + "/" +
                std::to_string(body.size())}};
        }
        return HttpReply{200, body};
    });
    a.global = {server.url()};
    const auto cache = f.dir("concurrent-cache");
    const d::Limits limits{200, 3000, 200, 2};
    std::stop_source cancel;
    std::promise<void> progressEntered, retryStarted;
    auto entered = progressEntered.get_future();
    auto started = retryStarted.get_future();
    std::mutex mutex;
    std::condition_variable release;
    bool released = false, first = true;
    auto cancelled = std::async(std::launch::async, [&] {
        try {
            d::fetch(a, nh::Region::Global, cache, cancel.get_token(),
                [&](std::uint64_t, std::uint64_t) {
                    std::unique_lock lock(mutex);
                    if (!first)
                        return;
                    first = false;
                    progressEntered.set_value();
                    if (!release.wait_for(lock, seconds{2}, [&] { return released; }))
                        throw std::runtime_error("Test callback gate timed out");
                }, limits);
            return false;
        } catch (const std::exception& e) {
            return std::string(e.what()).find("cancelled") != std::string::npos;
        }
    });
    if (entered.wait_for(seconds{2}) != std::future_status::ready) {
        cancel.request_stop();
        { std::lock_guard lock(mutex); released = true; }
        release.notify_all();
        throw std::runtime_error("Concurrent fixture did not reach progress gate");
    }
    auto retry = std::async(std::launch::async, [&] {
        retryStarted.set_value();
        return d::fetch(a, nh::Region::Global, cache, {}, {}, limits);
    });
    const bool retryReady = started.wait_for(seconds{1}) == std::future_status::ready;
    cancel.request_stop();
    { std::lock_guard lock(mutex); released = true; }
    release.notify_all();
    check(retryReady, "Concurrent retry did not start");
    check(cancelled.wait_for(seconds{2}) == std::future_status::ready && cancelled.get(),
          "Cancelled shared-cache caller did not exit");
    check(retry.wait_for(seconds{3}) == std::future_status::ready, "Shared-cache retry stuck");
    const auto final = retry.get();
    check(get(final) == body && d::digestFile(final) == a.sha256, "Concurrent retry finalized wrong bytes");
    check(server.requests().size() <= 2, "Concurrent cancellation exceeded retry budget");
}
void downloadProperties(Fixture& f, bool offline) {
    namespace d = nh::download_detail;
    const std::string hash = "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824";
    nh::Artifact a;
    a.sha256 = hash;
    a.size = 5;
    const d::Limits limits{200, 1000, 200, 2};
    auto fetch = [&](const fs::path& cache, const nh::Artifact& item) {
        return d::fetch(item, nh::Region::Global, cache, {}, {}, limits);
    };
    const auto outside = f.dir("download-outside");
    put(outside / "sentinel", "hello");
    const auto cache = f.dir("download-cache");
    for (auto suffix : {".blob", ".part", ".lock", ".banned.json", ".banned.json.tmp"}) {
        auto file = cache / (hash + suffix);
        // .tmp is checked when persisting a ban, covered separately below.
        if (std::string(suffix).ends_with(".tmp"))
            continue;
        if (std::string(suffix) == ".lock")
            fs::remove(file);
        fs::create_symlink(outside / "sentinel", file);
        rejects([&] { fetch(cache, a); });
        check(get(outside / "sentinel") == "hello", "Cache symlink changed sentinel");
        fs::remove(file);
    }
    fs::remove(cache / (hash + ".lock"));
    fs::create_hard_link(outside / "sentinel", cache / (hash + ".part"));
    rejects([&] { fetch(cache, a); });
    check(get(outside / "sentinel") == "hello", "Cache hardlink changed sentinel");
    fs::remove(cache / (hash + ".part"));
    const auto linked = f.root / "cache-link";
    fs::create_directory_symlink(outside, linked);
    rejects([&] { fetch(linked, a); });
    rejects([&] { fetch(linked / "child", a); });
    check(!fs::exists(outside / "child"), "Created child through cache symlink");
    put(cache / (hash + ".part"), "he");
    put(cache / (hash + ".banned.json"), "invalid state");
    rejects([&] { fetch(cache, a); });
    check(get(cache / (hash + ".part")) == "he", "Invalid ban state changed partial");
    fs::remove(cache / (hash + ".banned.json"));
    std::stop_source stop;
    stop.request_stop();
    rejects([&] { d::fetch(a, nh::Region::Auto, cache, stop.get_token(), {}, limits); });
    check(get(cache / (hash + ".part")) == "he", "Pre-cancel changed partial");
    for (std::uint64_t size : {0ULL, 1ULL, 1024ULL, std::numeric_limits<unsigned long long>::max()})
        for (std::uint64_t partial : {0ULL, 1ULL, 2048ULL, std::numeric_limits<unsigned long long>::max()})
            for (std::uint64_t available : {0ULL, 1ULL, 512ULL, std::numeric_limits<unsigned long long>::max()}) {
                const auto budget = d::diskBudget(size, partial, available);
                const auto remain = size > partial ? size - partial : 0;
                check(budget.remaining == remain, "Disk remainder overflow");
                check(budget.deficit == (remain > available ? remain - available : 0), "Disk deficit overflow");
            }
    for (const auto& url : {"file:///synthetic", "http://example.invalid/test", "https://user:pass@example.invalid/",
                           "https://example.invalid/\n"})
        check(!d::safeUrl(url), "Unsafe URL accepted");
    check(!d::safeUrl(std::string("https://example.invalid/\0suffix", 31)), "URL NUL accepted");
    auto invalid = a;
    invalid.size = 0;
    rejects([&] { fetch(cache, invalid); });
    auto file = outside / "sentinel";
    nh::store_detail::verify(file, a);
    invalid = a;
    invalid.sha256[0] = '1';
    rejects([&] { nh::store_detail::verify(file, invalid); });
    fs::create_symlink(file, outside / "artifact-link");
    rejects([&] { nh::store_detail::verify(outside / "artifact-link", a); });
    if (offline)
        return;
    concurrentCancelRetry(f);
    using nh::test::HttpFixture;
    using nh::test::HttpReply;
    HttpFixture unavailable([](const auto&) { return HttpReply{503, "unavailable"}; });
    HttpFixture unavailable2([](const auto&) { return HttpReply{503, "unavailable"}; });
    a.global = {unavailable.url(), unavailable2.url()};
    rejects([&] { fetch(f.dir("failover"), a); });
    check(unavailable.requests().size() == limits.attempts &&
          unavailable2.requests().size() == limits.attempts, "Failover exceeded finite attempt budget");
    HttpFixture loop([](const auto&) { return HttpReply{302, "", {"Location: /again"}}; });
    a.global = {loop.url()};
    rejects([&] { fetch(f.dir("redirect-loop"), a); });
    check(loop.requests().size() == 6, "Redirect loop not bounded");
    HttpFixture corrupt([](const auto&) { return HttpReply{200, "jello"}; });
    a.global = {corrupt.url()};
    const auto wrong = f.dir("wrong-digest");
    rejects([&] { fetch(wrong, a); });
    check(!fs::exists(wrong / (hash + ".blob")), "Digest mismatch finalized");
    const auto requestCount = corrupt.requests().size();
    rejects([&] { fetch(wrong, a); });
    check(corrupt.requests().size() == requestCount, "Corrupt mirror not banned");
    HttpFixture good([](const std::string& request) {
        if (request.find("Range: bytes=2-") != std::string::npos)
            return HttpReply{206, "llo", {"Content-Range: bytes 2-4/5"}};
        return HttpReply{200, "hello"};
    });
    a.global = {good.url()};
    check(get(fetch(cache, a)) == "hello", "Valid partial did not resume");
    check(good.requests().size() == 1 && good.requests().front().find("Range: bytes=2-") != std::string::npos,
          "Resume did not use validated offset");
    const auto guardedBan = f.dir("guarded-ban");
    fs::create_hard_link(outside / "sentinel", guardedBan / (hash + ".banned.json.tmp"));
    a.global = {corrupt.url()};
    rejects([&] { fetch(guardedBan, a); });
    check(get(outside / "sentinel") == "hello", "Ban temporary file changed sentinel");
}
} // namespace
int main(int argc, char** argv) {
    try {
        Fixture fixture;
        catalogProperties(fixture);
        stateProperties(fixture);
        downloadProperties(fixture, argc > 1 && std::string(argv[1]) == "--offline");
        std::cout << "Deterministic isolated security properties passed: " << checks << " checks\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Security properties: " << e.what() << '\n';
        return 1;
    }
}
