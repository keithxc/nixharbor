#include "catalog_tool.h"
#include "core/catalog_internal.h"

#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <chrono>
#include <map>
#include <memory>
#include <ostream>
#include <regex>
#include <set>
#include <stdexcept>

namespace nh::catalog_tool {
namespace {
using J = nlohmann::json;
using namespace std::chrono;
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using Bio = std::unique_ptr<BIO, decltype(&BIO_free)>;
using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
constexpr std::size_t catalogLimit = 2 * 1024 * 1024;
void require(bool ok, const char* reason) {
    if (!ok)
        throw std::runtime_error(reason);
}
struct Secret {
    std::string bytes;
    ~Secret() { OPENSSL_cleanse(bytes.data(), bytes.size()); }
};
const char* usage =
    "Offline catalog maintenance (no network, Nix, runtime state or profile changes).\n"
    "nixharbor-catalog-tool verify --catalog FILE --signature FILE [--public-key PEM] [--now UTC]\n"
    "nixharbor-catalog-tool keygen --local-test --private-key PEM --public-key PEM\n"
    "nixharbor-catalog-tool sign --catalog FILE --private-key PEM --output SIG [--now UTC]\n"
    "nixharbor-catalog-tool diff --old FILE --new FILE [--now UTC]\n"
    "UTC is YYYY-MM-DDTHH:MM:SSZ. Default is current UTC; set --now for reproducibility.\n"
    "verify defaults to embedded trust; external keys affect this offline tool only.\n"
    "diff checks unsigned candidates; it does not authenticate them. Outputs never overwrite.\n";
struct Options {
    std::string command;
    std::map<std::string, std::string> values;
    bool localTest{};
    std::string get(const std::string& name) const {
        auto found = values.find(name);
        return found == values.end() ? std::string{} : found->second;
    }
    std::string need(const std::string& name) const {
        auto value = get(name);
        require(!value.empty(), ("missing " + name).c_str());
        return value;
    }
};
Options options(const std::vector<std::string>& args) {
    require(!args.empty(), "command required; use --help");
    Options o;
    o.command = args.front();
    const std::map<std::string, std::set<std::string>> allowed = {
        {"verify", {"--catalog", "--signature", "--public-key", "--now"}},
        {"keygen", {"--private-key", "--public-key", "--local-test"}},
        {"sign", {"--catalog", "--private-key", "--output", "--now"}},
        {"diff", {"--old", "--new", "--now"}}};
    require(allowed.contains(o.command), "unknown command; use --help");
    std::set<std::string> seen;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto flag = args[i];
        require(allowed.at(o.command).contains(flag), "unknown option for command");
        require(seen.insert(flag).second, "duplicate option");
        if (flag == "--local-test") {
            o.localTest = true;
        } else {
            require(i + 1 < args.size() && !args[i + 1].starts_with("--") && !args[i + 1].empty(),
                    "option requires a value");
            o.values.emplace(flag, args[++i]);
        }
    }
    return o;
}
catalog_detail::Clock::time_point now(const Options& o) {
    const auto value = o.get("--now");
    if (value.empty())
        return catalog_detail::Clock::now();
    require(std::regex_match(value, std::regex("[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z")),
            "invalid --now UTC format");
    year_month_day day{year{std::stoi(value.substr(0, 4))},
                       month{static_cast<unsigned>(std::stoi(value.substr(5, 2)))},
                       std::chrono::day{static_cast<unsigned>(std::stoi(value.substr(8, 2)))}};
    const auto h = std::stoi(value.substr(11, 2)), m = std::stoi(value.substr(14, 2)),
               s = std::stoi(value.substr(17, 2));
    require(int(day.year()) >= 2020 && day.ok() && h < 24 && m < 60 && s < 60, "invalid --now UTC date");
    const auto result = sys_days{day} + hours{h} + minutes{m} + seconds{s};
    require(result <= floor<seconds>(catalog_detail::Clock::time_point::max()),
            "--now exceeds native clock range");
    return result;
}
std::string sha256(const std::string& bytes) {
    unsigned char hash[32];
    unsigned int size = 0;
    require(EVP_Digest(bytes.data(), bytes.size(), hash, &size, EVP_sha256(), nullptr) == 1 && size == 32,
            "SHA-256 failure");
    std::string result;
    constexpr char digits[] = "0123456789abcdef";
    for (auto c : hash) {
        result += digits[c >> 4];
        result += digits[c & 15];
    }
    return result;
}
Key keyFromPem(const std::string& bytes, bool secret) {
    Bio bio(BIO_new_mem_buf(bytes.data(), static_cast<int>(bytes.size())), BIO_free);
    require(bool(bio), "PEM allocation failure");
    // Explicit callback rejects encrypted keys without prompting on stdin.
    auto noPassword = [](char*, int, int, void*) -> int { return 0; };
    Key key(secret ? PEM_read_bio_PrivateKey(bio.get(), nullptr, noPassword, nullptr)
                   : PEM_read_bio_PUBKEY(bio.get(), nullptr, noPassword, nullptr), EVP_PKEY_free);
    require(key && EVP_PKEY_base_id(key.get()) == EVP_PKEY_ED25519, "expected unencrypted Ed25519 PEM key");
    char tail[512];
    for (;;) {
        const int n = BIO_read(bio.get(), tail, sizeof(tail));
        if (n <= 0)
            break;
        for (int i = 0; i < n; ++i)
            require(tail[i] == ' ' || tail[i] == '\n' || tail[i] == '\r' || tail[i] == '\t',
                    "unexpected data after PEM key");
    }
    return key;
}
std::string pem(EVP_PKEY* key, bool secret) {
    Bio bio(BIO_new(BIO_s_mem()), BIO_free);
    require(bio && (secret ? PEM_write_bio_PrivateKey(bio.get(), key, nullptr, nullptr, 0, nullptr, nullptr)
                           : PEM_write_bio_PUBKEY(bio.get(), key)) == 1, "PEM serialization failed");
    char* ptr = nullptr;
    const auto size = BIO_get_mem_data(bio.get(), &ptr);
    require(size > 0 && ptr, "empty serialized key");
    std::string result(ptr, static_cast<std::size_t>(size));
    if (secret)
        OPENSSL_cleanse(ptr, static_cast<std::size_t>(size));
    return result;
}
std::string sign(const std::string& bytes, EVP_PKEY* key) {
    Context context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    require(context && EVP_DigestSignInit(context.get(), nullptr, nullptr, nullptr, key) == 1,
            "Ed25519 signing initialization failed");
    std::string signature(64, '\0');
    std::size_t size = signature.size();
    require(EVP_DigestSign(context.get(), reinterpret_cast<unsigned char*>(signature.data()), &size,
                           reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()) == 1 && size == 64,
            "Ed25519 signing failed");
    return signature;
}
void verify(const std::string& bytes, const std::string& signature, EVP_PKEY* key) {
    require(signature.size() == 64, "signature must contain exactly 64 raw bytes");
    Context context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    require(context && EVP_DigestVerifyInit(context.get(), nullptr, nullptr, nullptr, key) == 1,
            "Ed25519 verification initialization failed");
    require(EVP_DigestVerify(context.get(), reinterpret_cast<const unsigned char*>(signature.data()),
                            signature.size(), reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()) == 1,
            "Ed25519 signature rejected");
}
J summary(const std::string& bytes, const Catalog& catalog) {
    return {{"apps", catalog.apps.size()}, {"catalogVersion", catalog.version},
            {"sha256", sha256(bytes)}};
}
// Treat identity fields as keys, so reordering apps/artifacts produces no review noise.
J normalized(const std::string& bytes) {
    auto root = J::parse(bytes);
    J apps = J::object();
    for (auto app : root.at("apps")) {
        J artifacts = J::object();
        for (const auto& artifact : app.at("artifacts"))
            artifacts[artifact.at("arch").get<std::string>()] = artifact;
        app["artifacts"] = artifacts;
        apps[app.at("appId").get<std::string>()] = app;
    }
    root["apps"] = apps;
    return root;
}
void generate(const Options& o, std::ostream& out) {
    require(o.localTest, "keygen requires --local-test; generated keys are not runtime trust anchors");
    const auto secretPath = o.need("--private-key"), publicPath = o.need("--public-key");
    require(std::filesystem::absolute(secretPath).lexically_normal() !=
                std::filesystem::absolute(publicPath).lexically_normal(), "key outputs must differ");
    io::checkOutput(secretPath, true);
    io::checkOutput(publicPath);
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> context(
        EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr), EVP_PKEY_CTX_free);
    EVP_PKEY* raw = nullptr;
    require(context && EVP_PKEY_keygen_init(context.get()) == 1 && EVP_PKEY_keygen(context.get(), &raw) == 1,
            "Ed25519 key generation failed");
    Key key(raw, EVP_PKEY_free);
    Secret secret{pem(key.get(), true)};
    // Each output is exclusive and durable. A second-write failure can leave the
    // first output; retain it safely rather than deleting a potentially replaced file.
    io::writeNew(secretPath, secret.bytes, true);
    io::writeNew(publicPath, pem(key.get(), false));
    out << J({{"algorithm", "Ed25519"}, {"localTest", true}}).dump(2) << '\n';
}
} // namespace
int run(const std::vector<std::string>& args, std::ostream& out, std::ostream& error) {
    try {
        if (args.size() == 1 && (args.front() == "--help" || args.front() == "help")) {
            out << usage;
            return 0;
        }
        const auto o = options(args);
        if (o.command == "keygen") {
            generate(o, out);
            return 0;
        }
        const auto time = now(o);
        if (o.command == "diff") {
            const auto oldBytes = io::read(o.need("--old"), catalogLimit);
            const auto newBytes = io::read(o.need("--new"), catalogLimit);
            const auto oldCatalog = catalog_detail::validateBytes(oldBytes, time);
            const auto newCatalog = catalog_detail::validateBytes(newBytes, time);
            const auto changes = J::diff(normalized(oldBytes), normalized(newBytes));
            out << J({{"authenticated", false}, {"changes", changes},
                      {"new", summary(newBytes, newCatalog)}, {"old", summary(oldBytes, oldCatalog)}}).dump(2) << '\n';
            return 0;
        }
        const auto bytes = io::read(o.need("--catalog"), catalogLimit);
        if (o.command == "verify") {
            const auto signature = io::read(o.need("--signature"), 64);
            Key key(nullptr, EVP_PKEY_free);
            const auto publicPath = o.get("--public-key");
            if (publicPath.empty())
                key.reset(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr,
                    catalog_detail::trustAnchor.data(), catalog_detail::trustAnchor.size()));
            else
                key = keyFromPem(io::read(publicPath, 16384), false);
            require(bool(key), "public key initialization failed");
            verify(bytes, signature, key.get());
            auto result = summary(bytes, catalog_detail::validateBytes(bytes, time));
            result["trust"] = publicPath.empty() ? "embedded" : "external-tool-only";
            out << result.dump(2) << '\n';
        } else {
            const auto catalog = catalog_detail::validateBytes(bytes, time);
            Secret secret{io::read(o.need("--private-key"), 16384, true)};
            auto key = keyFromPem(secret.bytes, true);
            const auto output = o.need("--output");
            io::writeNew(output, sign(bytes, key.get()));
            out << summary(bytes, catalog).dump(2) << '\n';
        }
        return 0;
    } catch (const std::exception& exception) {
        error << "nixharbor-catalog-tool: " << exception.what() << '\n';
        return 1;
    }
}
} // namespace nh::catalog_tool
