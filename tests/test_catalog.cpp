#include "../src/core/catalog_internal.h"
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using J = nlohmann::json;
using namespace std::chrono;
using nh::catalog_detail::Clock;
int checks = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok)
        throw std::runtime_error(what);
}
void rejects(const std::function<void()>& f, const char* what) {
    bool rejected = false;
    try {
        f();
    } catch (const std::exception&) {
        rejected = true;
    }
    check(rejected, what);
}
std::string read(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
        throw std::runtime_error("test read");
    return {std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
}
void write(const fs::path& path, const std::string& s) {
    std::ofstream stream(path, std::ios::binary);
    stream.write(s.data(), s.size());
    if (!stream)
        throw std::runtime_error("test write");
}
struct Keys {
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{nullptr, EVP_PKEY_free};
    nh::catalog_detail::PublicKey pub{};
    Keys() {
        std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(
            EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr), EVP_PKEY_CTX_free);
        EVP_PKEY* p = nullptr;
        check(ctx && EVP_PKEY_keygen_init(ctx.get()) == 1 && EVP_PKEY_keygen(ctx.get(), &p) == 1, "keygen");
        key.reset(p);
        std::size_t size = pub.size();
        check(EVP_PKEY_get_raw_public_key(key.get(), pub.data(), &size) == 1 && size == 32, "public key");
    }
    std::string sign(const std::string& s) {
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        check(ctx && EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) == 1, "sign init");
        std::string sig(64, '\0');
        std::size_t size = sig.size();
        check(EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(sig.data()), &size,
                             reinterpret_cast<const unsigned char*>(s.data()), s.size()) == 1 &&
                  size == 64,
              "sign");
        return sig;
    }
};
struct Temp {
    fs::path root;
    Temp() {
        const auto* env = std::getenv("MYGIT_TESTS_DIR");
        if (!env || !*env)
            throw std::runtime_error("MYGIT_TESTS_DIR required");
        fs::create_directories(env);
        auto s = (fs::path(env) / "catalog-unit-XXXXXX").string();
        if (!mkdtemp(s.data()))
            throw std::runtime_error("mkdtemp");
        root = s;
    }
    ~Temp() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};
int main(int argc, char** argv) {
    try {
        Temp temp;
        Keys keys;
        const auto now = sys_days{year{2026} / 12 / 12} + hours{12};
        fs::path source =
            argc > 1 ? fs::path(argv[1]) : fs::path(__FILE__).parent_path().parent_path() / "catalog";
        auto sample = J::parse(read(source / "sample-catalog.json"));
        // Authenticate the bundled sample at its signed issue time, independent of
        // the wall clock. Production still uses Clock::now() and rejects expiry.
        const auto utc = [](const std::string& t) {
            return sys_days{year{std::stoi(t.substr(0, 4))} /
                            month{static_cast<unsigned>(std::stoi(t.substr(5, 2)))} /
                            day{static_cast<unsigned>(std::stoi(t.substr(8, 2)))}} +
                   hours{std::stoi(t.substr(11, 2))} + minutes{std::stoi(t.substr(14, 2))} +
                   seconds{std::stoi(t.substr(17, 2))};
        };
        const auto issued = utc(sample.at("issuedAt"));
        const auto expires = utc(sample.at("expiresAt"));
        auto signedCatalog =
            nh::catalog_detail::load(source, temp.root / "embedded", nh::catalog_detail::trustAnchor, issued);
        check(signedCatalog.version == 4, "reviewed bundled catalog version");
        check(nh::catalog_detail::load(source, temp.root / "embedded", nh::catalog_detail::trustAnchor,
                                       expires - seconds{1})
                      .version == signedCatalog.version,
              "authentic sample before expiry");
        rejects(
            [&] {
                nh::catalog_detail::load(source, temp.root / "embedded-expired",
                                         nh::catalog_detail::trustAnchor, expires);
            },
            "authentic sample expiry exclusive");
        rejects(
            [&] {
                nh::catalog_detail::load(source, temp.root / "embedded-future",
                                         nh::catalog_detail::trustAnchor, issued - seconds{1});
            },
            "authentic sample before issue");
        check(!fs::exists(temp.root / "embedded-expired"), "expired sample cannot create state");
        for (const auto& app : signedCatalog.apps) {
            check(app.artifacts.size() == 2, "all bundled apps have both architectures");
            for (const auto& art : app.artifacts)
                check(!art.cn.empty() && !art.global.empty(), "bundled alternative delivery URLs");
        }
        check(signedCatalog.apps[0].license == "GPL-2.0-or-later", "VLC player license");
        // Synthetic fixtures have a controlled lifetime and version sequence.
        sample["catalogVersion"] = 1;
        sample["issuedAt"] = "2026-12-12T00:00:00Z";
        sample["expiresAt"] = "2027-03-11T00:00:00Z";
        for (auto& app : sample["apps"])
            app["lastVerifiedDate"] = "2026-12-12";
        check(signedCatalog.apps.size() == 12, "signed catalog has twelve reviewed apps");
        for (std::size_t i = 6; i < sample["apps"].size(); ++i) {
            for (const auto* category : {"media", "communication", "graphics", "utilities", "internet", "office", "development"}) {
                if (sample["apps"][i]["category"] == category)
                    continue;
                auto bad = sample;
                bad["apps"][i]["category"] = category;
                rejects([&] { nh::catalog_detail::validateBytes(bad.dump(), now); }, "exact v4 category");
            }
            for (const auto* region : {"cn", "global"}) {
                auto bad = sample;
                bad["apps"][i]["artifacts"][0][region] = sample["apps"][0]["artifacts"][0][region];
                rejects([&] { nh::catalog_detail::validateBytes(bad.dump(), now); }, "v4 cross-app source path");
            }
            auto bad = sample;
            bad["apps"][i]["artifacts"][0]["recipeType"] = "verified-deb-wrap";
            rejects([&] { nh::catalog_detail::validateBytes(bad.dump(), now); }, "v4 vendor wrapper rejected");
        }
        const auto data = temp.root / "data";
        fs::create_directory(data);
        const auto state = temp.root / "state";
        auto putBytes = [&](const std::string& s) {
            write(data / "sample-catalog.json", s);
            write(data / "sample-catalog.json.sig", keys.sign(s));
        };
        auto put = [&](const J& j) { putBytes(j.dump()); };
        auto load = [&](Clock::time_point t) { return nh::catalog_detail::load(data, state, keys.pub, t); };
        auto invalid = [&](const std::function<void(J&)>& mutate, const char* what) {
            auto j = sample;
            mutate(j);
            put(j);
            // No prior version: validation must reject before state/equivocation
            // checks, otherwise an invalid fixture could pass for the wrong reason.
            rejects([&] { nh::catalog_detail::load(data, temp.root / "invalid-input", keys.pub, now); },
                    what);
            check(!fs::exists(temp.root / "invalid-input"), "invalid metadata cannot create state");
        };
        put(sample);
        auto c = load(now);
        check(c.version == 1 && c.apps.size() == 12, "valid signed v4-size catalog fixture");
        check(load(now).version == 1, "same bytes/version accepted");
        const auto initial = read(state / "catalog-state.json");
        // Wrapper fixtures exercise signed metadata and reviewed URL policy only;
        // no AppImage download or binary acceptance is claimed by these bytes.
        for (const auto* typ : {"verified-deb-wrap", "verified-appimage-wrap"}) {
            for (const auto* arch : {"x86_64-linux", "aarch64-linux"}) {
                auto vendor = sample;
                vendor["catalogVersion"] = 2;
                auto& artifacts = vendor["apps"][1]["artifacts"];
                artifacts = J::array({artifacts[0]});
                auto& art = artifacts[0];
                art["arch"] = arch;
                art["recipeType"] = typ;
                const auto file = std::string("WeChatLinux_") +
                                  (std::string(arch) == "x86_64-linux" ? "x86_64" : "arm64") +
                                  (std::string(typ) == "verified-deb-wrap" ? ".deb" : ".AppImage");
                art["cn"] = J::array({"https://dldir1.qq.com/weixin/Universal/Linux/" + file});
                art["global"] = J::array({"https://dldir1v6.qq.com/weixin/Universal/Linux/" + file});
                auto accept = [&] {
                    put(vendor);
                    return nh::catalog_detail::load(data, temp.root / "vendor-state", keys.pub, now);
                };
                check(accept().version == 2, "both wrapper types and architectures");
                for (const auto* host : {"dldir1.qq.com", "dldir1v6.qq.com"}) {
                    art["cn"] = J::array();
                    art["global"] =
                        J::array({"https://" + std::string(host) + "/weixin/Universal/Linux/" + file});
                    // Use a new state for each same-version fixture.
                    put(vendor);
                    check(nh::catalog_detail::load(data, temp.root / file / host, keys.pub, now).version == 2,
                          "each vendor host independently allowed");
                }
                auto refused = [&](const J& bad, const char* message) {
                    put(bad);
                    rejects(
                        [&] { nh::catalog_detail::load(data, temp.root / "rejected-vendor", keys.pub, now); },
                        message);
                };
                auto changed = vendor;
                changed["apps"][1]["artifacts"][0]["sha256"] = std::string(64, '1');
                put(vendor);
                write(data / "sample-catalog.json", changed.dump());
                rejects(
                    [&] { nh::catalog_detail::load(data, temp.root / "unsigned-wrapper", keys.pub, now); },
                    "wrapper metadata must be signed");
                auto bad = vendor;
                bad["apps"][1]["artifacts"][0]["recipeType"] =
                    std::string(typ) == "verified-deb-wrap" ? "verified-appimage-wrap" : "verified-deb-wrap";
                refused(bad, "wrapper extension must match recipe type");
                bad = vendor;
                bad["apps"][1]["artifacts"][0]["arch"] =
                    std::string(arch) == "x86_64-linux" ? "aarch64-linux" : "x86_64-linux";
                refused(bad, "wrapper architecture mismatch");
                for (const auto* suffix : {".evil.example/", "/../", "/%2e%2e/", "/?token=changed"}) {
                    bad = vendor;
                    bad["apps"][1]["artifacts"][0]["global"] =
                        J::array({"https://dldir1.qq.com" + std::string(suffix) + file});
                    refused(bad, "wrapper exact host and path policy");
                }
                bad = vendor;
                bad["apps"][1]["artifacts"][0]["sha256"] = std::string(64, '0');
                refused(bad, "wrapper requires digest");
                bad = vendor;
                bad["apps"][1]["artifacts"][0].erase("size");
                refused(bad, "wrapper requires signed size");
                // Avoid state equivocation between the two recipe fixtures.
                fs::remove_all(temp.root / "vendor-state");
            }
        }
        for (const auto* arch : {"x86_64-linux", "aarch64-linux"}) {
            auto qq = sample;
            qq["catalogVersion"] = 2;
            auto& arts = qq["apps"][2]["artifacts"];
            arts = J::array({arts[0]});
            auto& art = arts[0];
            art["arch"] = arch;
            art["recipeType"] = "verified-deb-wrap";
            art["cn"] = J::array();
            const auto u =
                std::string("https://qqdl.gtimg.cn/qqfile/QQNTV2/9.9.37/release/816b3c79/QQ_3.2.35_261103_") +
                (std::string(arch) == "x86_64-linux" ? "amd64" : "arm64") + "_01.deb";
            art["global"] = J::array({u});
            put(qq);
            check(nh::catalog_detail::load(data, temp.root / arch, keys.pub, now).version == 2,
                  "QQ pinned deb for both archs");
            art["global"] = J::array({u + "?changed"});
            put(qq);
            rejects([&] { nh::catalog_detail::load(data, temp.root / "bad-qq", keys.pub, now); },
                    "QQ exact release URL");
            art["recipeType"] = "verified-appimage-wrap";
            art["global"] = J::array({u.substr(0, u.size() - 4) + ".AppImage"});
            put(qq);
            rejects([&] { nh::catalog_detail::load(data, temp.root / "bad-qq", keys.pub, now); },
                    "QQ AppImage path not reviewed");
        }
        put(sample);
        write(data / "sample-catalog.json", sample.dump() + " ");
        rejects([&] { load(now); }, "exact-byte tamper");
        check(initial == read(state / "catalog-state.json"), "tamper does not advance state");
        put(sample);
        auto sig = read(data / "sample-catalog.json.sig");
        sig[0] ^= 1;
        write(data / "sample-catalog.json.sig", sig);
        rejects([&] { load(now); }, "signature tamper");
        rejects([&] { nh::catalog_detail::load(data, temp.root / "untouched", keys.pub, now); },
                "invalid signature before state creation");
        check(!fs::exists(temp.root / "untouched"), "invalid signature cannot create state");
        write(data / "sample-catalog.json.sig", sig.substr(1));
        rejects([&] { load(now); }, "short signature");
        write(data / "sample-catalog.json.sig", sig + std::string(1, '\0'));
        rejects([&] { load(now); }, "long/invalid signature");
        put(sample);
        Keys other;
        rejects([&] { nh::catalog_detail::load(data, state, other.pub, now); }, "wrong trust anchor");
        rejects([&] { nh::loadCatalog(data, state); }, "production cannot accept test signing key");
        invalid([](J& j) { j["catalogVersion"] = 0; }, "zero version");
        invalid([](J& j) { j["catalogVersion"] = -1; }, "negative version");
        invalid([](J& j) { j["catalogVersion"] = 1.0; }, "floating version");
        invalid([](J& j) { j["catalogVersion"] = 9007199254740992ULL; }, "oversized version");
        invalid([](J& j) { j["schemaVersion"] = 2; }, "schema version");
        invalid([](J& j) { j["shell"] = "bad"; }, "unknown root field");
        invalid([](J& j) { j.erase("apps"); }, "missing root field");
        invalid([](J& j) { j["nixpkgsRevision"] = "nixos-unstable"; }, "mutable revision");
        invalid([](J& j) { j["issuedAt"] = "2026-12-13T00:00:00Z"; }, "future issued");
        invalid([](J& j) { j["expiresAt"] = "2026-12-12T12:00:00Z"; }, "expiration exclusive");
        invalid([](J& j) { j["expiresAt"] = "2026-02-30T00:00:00Z"; }, "invalid real calendar date");
        invalid([](J& j) { j["expiresAt"] = "2027-12-14T00:00:00Z"; }, "excessive validity");
        invalid([](J& j) { j["issuedAt"] = "2026-12-10T24:00:00Z"; }, "invalid hour");
        invalid([](J& j) { j["apps"] = J::array(); }, "empty applications");
        invalid([](J& j) { j["apps"][1] = j["apps"][0]; }, "duplicate ids");
        invalid([](J& j) { j["apps"][0]["appId"] = "VLC"; }, "noncanonical id");
        invalid([](J& j) { j["apps"][0]["appId"] = "../evil"; }, "unsafe id");
        invalid([](J& j) { j["apps"][0]["category"] = "utilities"; }, "wrong category");
        invalid([](J& j) { j["apps"][0]["publisher"] = 7; }, "publisher type");
        invalid([](J& j) { j["apps"][0]["lastVerifiedDate"] = "2026-12-13"; }, "future verification date");
        invalid([](J& j) { j["apps"][0]["nameEn"] = ""; }, "empty name");
        invalid([](J& j) { j["apps"][0]["nameEn"] = "a\nb"; }, "name control");
        invalid([](J& j) { j["apps"][0]["requiresConsent"] = 1; }, "consent type");
        invalid([](J& j) { j["apps"][1]["requiresConsent"] = false; }, "vendor consent required");
        invalid([](J& j) { j["apps"][0]["aliases"] = J::array({"x", "x"}); }, "duplicate alias");
        invalid([](J& j) { j["apps"][0]["artifacts"][0]["arch"] = "aarch64-darwin"; }, "unsupported arch");
        invalid(
            [](J& j) {
                auto& a = j["apps"][0]["artifacts"];
                a.push_back(a[0]);
            },
            "duplicate arch");
        invalid([](J& j) { j["apps"][0]["artifacts"][0]["recipeType"] = "shell"; }, "recipe allowlist");
        invalid([](J& j) { j["apps"][0]["artifacts"][0]["sha256"] = "x"; }, "digest format");
        invalid([](J& j) { j["apps"][0]["artifacts"][0]["sha256"] = std::string(64, '0'); }, "zero digest");
        invalid([](J& j) { j["apps"][0]["artifacts"][0]["size"] = 0; }, "zero size");
        invalid([](J& j) { j["apps"][0]["artifacts"][0]["size"] = 1.5; }, "fractional size");
        for (const auto* u :
             {"http://example.org/a", "file:///etc/passwd", "https://user@example.org/a",
              "https://127.0.0.1/a", "https://x.local/a", "https://example.org/a#fragment",
              "https://example.org:443/a", "https://example.org/%0a", "https://example.org/%zz",
              "https://raw.githubusercontent.com/NixOS/nixpkgs/master/default.nix"})
            invalid([&](J& j) { j["apps"][0]["artifacts"][0]["global"] = J::array({u}); },
                    "unsafe/unpinned URL");
        invalid(
            [](J& j) {
                auto& a = j["apps"][0]["artifacts"][0];
                a["cn"] = J::array();
                a["global"] = J::array();
            },
            "no mirrors");
        invalid([](J& j) { j["apps"][0]["artifacts"][0]["command"] = "evil"; }, "unknown artifact field");
        invalid(
            [](J& j) {
                j["apps"][0]["artifacts"][0]["cn"] = J::array(
                    {"https://cdn.jsdmirror.com/gh/NixOS/nixpkgs@master/pkgs/by-name/vl/vlc/package.nix"});
            },
            "mutable CN revision");
        invalid([](J& j) { j["apps"][0]["artifacts"][0]["cn"] = j["apps"][2]["artifacts"][0]["cn"]; },
                "CN recipe app path mismatch");
        for (const auto* field :
             {"command", "shell", "installScript", "nixExpression", "attribute", "executable"}) {
            invalid([&](J& j) { j[field] = "evil"; }, "executable root field");
            invalid([&](J& j) { j["apps"][0][field] = "evil"; }, "executable app field");
            invalid([&](J& j) { j["apps"][1]["artifacts"][0][field] = "evil"; }, "executable wrapper field");
        }
        invalid([](J& j) { j["apps"][0]["artifacts"][0]["recipeType"] = "verified-appimage-wrap"; },
                "VLC vendor wrapper not reviewed");
        auto duplicate = sample.dump();
        duplicate.insert(1, "\"catalogVersion\":1,");
        putBytes(duplicate);
        rejects([&] { load(now); }, "duplicate JSON root key");
        auto duplicateNested = sample.dump();
        const auto pos = duplicateNested.find("\"appId\":");
        duplicateNested.insert(pos, "\"appId\":\"vlc\",");
        putBytes(duplicateNested);
        rejects([&] { load(now); }, "duplicate JSON nested key");
        check(initial == read(state / "catalog-state.json"), "invalid signed inputs preserve state");
        put(sample);
        rejects([&] { load(sys_days{year{2027} / 3 / 11}); }, "expired authentic catalog");
        rejects([&] { load(now - seconds{1}); }, "saved time clock rollback");
        auto next = sample;
        next["catalogVersion"] = 2;
        put(next);
        check(load(now).version == 2, "advance version");
        put(sample);
        rejects([&] { load(now); }, "rollback valid signature");
        next["apps"][0]["nameEn"] = "Changed";
        put(next);
        rejects([&] { load(now); }, "same-version equivocation");
        next["catalogVersion"] = 3;
        put(next);
        check(load(now).version == 3, "new signed content");
        write(state / "catalog-state.json", "broken");
        rejects([&] { load(now); }, "corrupt state fail closed");
        fs::remove(state / "catalog-state.json");
        fs::create_symlink(temp.root / "outside", state / "catalog-state.json");
        rejects([&] { load(now); }, "state symlink rejected");
        check(!fs::exists(temp.root / "outside"), "symlink target untouched");
        fs::remove(state / "catalog-state.json");
        chmod((state / "catalog.lock").c_str(), 0666);
        rejects([&] { load(now); }, "unsafe lock rejected");
        chmod((state / "catalog.lock").c_str(), 0600);
        fs::remove(state / "catalog.lock");
        fs::create_symlink(temp.root / "outside", state / "catalog.lock");
        rejects([&] { load(now); }, "lock symlink rejected");
        check(!fs::exists(temp.root / "outside"), "lock symlink target untouched");
        // Concurrent independent readers all contend on the same durable monotonic state.
        const auto concurrent = temp.root / "concurrent";
        fs::create_directory(concurrent);
        std::vector<fs::path> inputs;
        for (unsigned i = 1; i <= 8; ++i) {
            auto d = temp.root / ("input-" + std::to_string(i));
            fs::create_directory(d);
            auto j = sample;
            j["catalogVersion"] = i;
            auto bytes = j.dump();
            write(d / "sample-catalog.json", bytes);
            write(d / "sample-catalog.json.sig", keys.sign(bytes));
            inputs.push_back(d);
        }
        std::vector<pid_t> children;
        for (const auto& d : inputs) {
            const auto child = fork();
            check(child >= 0, "fork");
            if (child == 0) {
                try {
                    nh::catalog_detail::load(d, concurrent, keys.pub, now);
                } catch (...) {
                }
                _exit(0);
            }
            children.push_back(child);
        }
        for (auto child : children) {
            int status = 0;
            check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
                  "child exit");
        }
        check(J::parse(read(concurrent / "catalog-state.json"))["version"] == 8,
              "parallel highest version wins");
        rejects([&] { nh::catalog_detail::load(inputs.front(), concurrent, keys.pub, now); },
                "parallel rollback blocked");
        const auto& wechat = c.apps[1];
        check(nh::matches(wechat, "微信"), "Chinese search");
        check(nh::matches(wechat, "WECHAT"), "English case folding");
        check(nh::matches(wechat, "  WeIxIn  "), "alias and trim search");
        check(nh::matches(wechat, "", "communication"), "category filter");
        check(!nh::matches(wechat, "微信", "graphics"), "category exclusion");
        check(!nh::matches(wechat, "missing"), "search miss");
        check(nh::artifactFor(wechat, "x86_64-linux") != nullptr, "supported arch");
        check(nh::artifactFor(wechat, "aarch64-linux") != nullptr, "supported ARM app arch");
        check(nh::artifactFor(wechat, "riscv64-linux") == nullptr, "unsupported app arch");
        check(!nh::hostArch().empty(), "host arch");
        std::cout << "catalog: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "catalog test failed: " << e.what() << '\n';
        return 1;
    }
}
