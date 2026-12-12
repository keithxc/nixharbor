#include "catalog_internal.h"
#include "filesystem_internal.h"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <memory>
#include <regex>
#include <set>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace nh {
namespace {
using J = nlohmann::json;
using namespace std::chrono;
constexpr std::uint64_t maxInteger = 9007199254740991ULL;
[[noreturn]] void bad(const std::string& reason) {
    throw std::runtime_error("Catalog: " + reason);
}
void require(bool ok, const std::string& reason) {
    if (!ok)
        bad(reason);
}
struct Fd {
    int n;
    explicit Fd(int value) : n(value) {
        require(n >= 0, "cannot open file/directory");
    }
    ~Fd() {
        if (n >= 0)
            ::close(n);
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
std::string readFd(int fd, std::size_t limit) {
    struct stat st{};
    require(fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 &&
                static_cast<std::uint64_t>(st.st_size) <= limit,
            "invalid file or size");
    std::string result;
    char buf[8192];
    for (;;) {
        const auto n = ::read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR)
            continue;
        require(n >= 0, "read failed");
        if (!n)
            break;
        require(result.size() + static_cast<std::size_t>(n) <= limit, "file too large");
        result.append(buf, static_cast<std::size_t>(n));
    }
    return result;
}
std::string readAt(int dir, const char* file, std::size_t limit) {
    Fd fd(openat(dir, file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    return readFd(fd.n, limit);
}
std::string hex(const unsigned char* bytes, std::size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (std::size_t i = 0; i < size; ++i) {
        out += digits[bytes[i] >> 4];
        out += digits[bytes[i] & 15];
    }
    return out;
}
std::string digest(const std::string& bytes) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int size = 0;
    require(EVP_Digest(bytes.data(), bytes.size(), out, &size, EVP_sha256(), nullptr) == 1,
            "SHA-256 failure");
    return hex(out, size);
}
void verify(const std::string& bytes, const std::string& sig, const catalog_detail::PublicKey& key) {
    require(sig.size() == 64, "detached signature must be exactly 64 raw bytes");
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> pkey(
        EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, key.data(), key.size()), EVP_PKEY_free);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    require(pkey && ctx && EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, pkey.get()) == 1,
            "Ed25519 initialization failure");
    require(EVP_DigestVerify(ctx.get(), reinterpret_cast<const unsigned char*>(sig.data()), sig.size(),
                             reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()) == 1,
            "Ed25519 signature rejected");
}
J parse(const std::string& bytes) {
    std::vector<std::set<std::string>> keys;
    return J::parse(bytes, [&](int depth, J::parse_event_t event, J& value) {
        require(depth <= 16, "JSON nesting limit exceeded");
        if (event == J::parse_event_t::object_start)
            keys.emplace_back();
        if (event == J::parse_event_t::key)
            require(!keys.empty() && keys.back().insert(value.get<std::string>()).second,
                    "duplicate JSON key");
        if (event == J::parse_event_t::object_end)
            keys.pop_back();
        return true;
    });
}
void fields(const J& obj, std::initializer_list<const char*> expected,
            std::initializer_list<const char*> optional = {}) {
    require(obj.is_object(), "expected object");
    for (const auto* key : expected)
        require(obj.contains(key), std::string("missing field ") + key);
    for (const auto& [key, value] : obj.items()) {
        (void)value;
        const auto includes = [&](auto list) {
            return std::any_of(list.begin(), list.end(), [&](const char* field) { return key == field; });
        };
        require(includes(expected) || includes(optional), "unknown object field");
    }
}
std::string text(const J& obj, const char* key, std::size_t max = 512) {
    require(obj.at(key).is_string(), std::string("expected string: ") + key);
    const auto s = obj.at(key).get<std::string>();
    require(!s.empty() && s.size() <= max, std::string("invalid string length: ") + key);
    for (unsigned char c : s)
        require(c >= 32 && c != 127, "control character in string");
    return s;
}
std::uint64_t integer(const J& obj, const char* key, std::uint64_t max = maxInteger) {
    const auto& v = obj.at(key);
    require(v.is_number_unsigned(), std::string("expected unsigned integer: ") + key);
    const auto n = v.get<std::uint64_t>();
    require(n > 0 && n <= max, std::string("integer out of range: ") + key);
    return n;
}
bool pattern(const std::string& value, const char* re) {
    return std::regex_match(value, std::regex(re));
}
sys_seconds date(const std::string& s, bool timestamp) {
    require(pattern(s, timestamp ? "[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z"
                                 : "[0-9]{4}-[0-9]{2}-[0-9]{2}"),
            "invalid UTC date format");
    const auto y = std::stoi(s.substr(0, 4)), m = std::stoi(s.substr(5, 2)), d = std::stoi(s.substr(8, 2));
    year_month_day day{year{y}, month{static_cast<unsigned>(m)}, std::chrono::day{static_cast<unsigned>(d)}};
    require(y >= 2020 && day.ok(), "invalid calendar date");
    auto result = sys_seconds{sys_days{day}};
    if (timestamp) {
        auto h = std::stoi(s.substr(11, 2)), minute = std::stoi(s.substr(14, 2)),
             sec = std::stoi(s.substr(17, 2));
        require(h < 24 && minute < 60 && sec < 60, "invalid UTC time");
        result += hours{h} + minutes{minute} + seconds{sec};
    }
    return result;
}
const std::map<std::string, std::pair<std::string, std::string>> recipes = {
    {"vlc", {"media", "pkgs/by-name/vl/vlc/package.nix"}},
    {"wechat", {"communication", "pkgs/by-name/we/wechat/package.nix"}},
    {"qq", {"communication", "pkgs/by-name/qq/qq/package.nix"}},
    {"gimp", {"graphics", "pkgs/applications/graphics/gimp/default.nix"}},
    {"inkscape", {"graphics", "pkgs/applications/graphics/inkscape/default.nix"}},
    {"alacritty", {"utilities", "pkgs/by-name/al/alacritty/package.nix"}},
    {"firefox", {"internet", "pkgs/applications/networking/browsers/firefox/wrapper.nix"}},
    {"libreoffice", {"office", "pkgs/applications/office/libreoffice/default.nix"}},
    {"vscodium", {"development", "pkgs/applications/editors/vscode/vscodium.nix"}},
    {"obs-studio", {"media", "pkgs/applications/video/obs-studio/default.nix"}},
    {"audacity", {"media", "pkgs/by-name/au/audacity/package.nix"}},
    {"thunderbird", {"communication", "pkgs/applications/networking/mailreaders/thunderbird/wrapper.nix"}}};
void url(const std::string& s) {
    require(s.size() <= 2048 && pattern(s, "https://[a-z0-9]+([.-][a-z0-9]+)*(/[A-Za-z0-9_./"
                                           "~!$&'()*+,;=:@%-]*)?(\\?[A-Za-z0-9_./~!$&'()*+,;=:@%?-]*)?"),
            "only absolute HTTPS URLs without credentials, port or fragment allowed");
    const auto end = s.find('/', 8);
    const auto host = s.substr(8, end == std::string::npos ? end : end - 8);
    require(host.find('.') != std::string::npos && host != "localhost" && !pattern(host, "[0-9.]+") &&
                !host.ends_with(".local"),
            "local/numeric URL host rejected");
    for (std::size_t i = 0; i < s.size(); ++i)
        if (s[i] == '%') {
            require(i + 2 < s.size() && pattern(s.substr(i + 1, 2), "[A-Fa-f0-9]{2}"), "invalid URL escape");
            const auto n = std::stoi(s.substr(i + 1, 2), nullptr, 16);
            require(n > 32 && n != 127 && n != '\\', "escaped URL control character");
            i += 2;
        }
}
std::vector<std::string> urls(const J& v) {
    require(v.is_array() && v.size() <= 8, "invalid mirror list");
    std::vector<std::string> result;
    std::set<std::string> unique;
    for (const auto& e : v) {
        require(e.is_string(), "URL must be string");
        auto s = e.get<std::string>();
        url(s);
        require(unique.insert(s).second, "duplicate mirror");
        result.push_back(s);
    }
    return result;
}
std::vector<std::string> reviewedSources(const std::string& app, const Artifact& artifact) {
    if (artifact.recipeType == "nixpkgs-attr") {
        const auto path = std::string(catalog_detail::recipeRevision) + "/" + recipes.at(app).second;
        return {"https://raw.githubusercontent.com/NixOS/nixpkgs/" + path,
                "https://cdn.jsdmirror.com/gh/NixOS/nixpkgs@" + path};
    }
    if (app == "wechat") {
        const auto file = std::string("WeChatLinux_") +
                          (artifact.arch == "x86_64-linux" ? "x86_64" : "arm64") +
                          (artifact.recipeType == "verified-deb-wrap" ? ".deb" : ".AppImage");
        return {"https://dldir1v6.qq.com/weixin/Universal/Linux/" + file,
                "https://dldir1.qq.com/weixin/Universal/Linux/" + file};
    }
    // Only the pinned QQ deb release has a reviewed delivery path. Adding QQ
    // AppImage (or another vendor) requires a code review, not catalog fields.
    require(app == "qq" && artifact.recipeType == "verified-deb-wrap", "unreviewed vendor recipe");
    return {std::string("https://qqdl.gtimg.cn/qqfile/QQNTV2/9.9.37/release/816b3c79/QQ_3.2.35_261103_") +
            (artifact.arch == "x86_64-linux" ? "amd64" : "arm64") + "_01.deb"};
}
struct Validated {
    Catalog catalog;
    sys_seconds issued, expires;
};
Validated validate(const J& root, sys_seconds now) {
    fields(root, {"schemaVersion", "catalogVersion", "issuedAt", "expiresAt", "nixpkgsRevision", "apps"});
    require(integer(root, "schemaVersion", 1) == 1, "unsupported schema");
    require(text(root, "nixpkgsRevision") == catalog_detail::recipeRevision, "unsupported Nixpkgs revision");
    Validated v;
    v.catalog.version = integer(root, "catalogVersion");
    v.issued = date(text(root, "issuedAt"), true);
    v.expires = date(text(root, "expiresAt"), true);
    require(v.issued <= now && v.expires > now && v.expires > v.issued && v.expires - v.issued <= days{366},
            "catalog not yet valid, expired or excessive lifetime");
    const auto& apps = root.at("apps");
    require(apps.is_array() && !apps.empty() && apps.size() <= recipes.size(), "invalid apps list");
    std::set<std::string> ids;
    for (const auto& obj : apps) {
        fields(obj, {"appId", "nameEn", "nameZh", "publisher", "version", "category", "license",
                     "redistribution", "lastVerifiedDate", "aliases", "requiresConsent", "artifacts"},
                    {"summary", "summaryEn", "summaryZh", "keywords"});
        App a;
        a.appId = text(obj, "appId", 64);
        require(recipes.contains(a.appId) && ids.insert(a.appId).second, "unknown or duplicate appId");
        a.nameEn = text(obj, "nameEn");
        a.nameZh = text(obj, "nameZh");
        for (auto [key, target] : {std::pair{"summary", &a.summary}, {"summaryEn", &a.summaryEn},
                                  {"summaryZh", &a.summaryZh}})
            if (obj.contains(key))
                *target = text(obj, key, 1024);
        a.publisher = text(obj, "publisher");
        a.version = text(obj, "version", 128);
        a.category = text(obj, "category", 32);
        a.license = text(obj, "license");
        require(a.category == recipes.at(a.appId).first, "invalid application category");
        require(pattern(a.version, "[A-Za-z0-9][A-Za-z0-9.+_-]{0,127}"), "invalid application version");
        a.redistribution = text(obj, "redistribution", 4096);
        a.lastVerifiedDate = text(obj, "lastVerifiedDate", 10);
        require(date(a.lastVerifiedDate, false) <= floor<days>(v.issued), "future verification date");
        require(obj.at("requiresConsent").is_boolean(), "requiresConsent must be boolean");
        a.requiresConsent = obj.at("requiresConsent").get<bool>();
        require((a.appId != "wechat" && a.appId != "qq") || a.requiresConsent,
                "vendor terms consent required");
        const auto& aliases = obj.at("aliases");
        require(aliases.is_array() && aliases.size() <= 32, "invalid aliases");
        std::set<std::string> names;
        for (const auto& alias : aliases) {
            J wrapped = {{"alias", alias}};
            auto s = text(wrapped, "alias", 128);
            require(names.insert(s).second, "duplicate alias");
            a.aliases.push_back(s);
        }
        if (obj.contains("keywords")) {
            const auto& keywords = obj.at("keywords");
            require(keywords.is_array() && keywords.size() <= 32, "invalid keywords");
            std::set<std::string> unique;
            for (const auto& keyword : keywords) {
                J wrapped = {{"keyword", keyword}};
                auto s = text(wrapped, "keyword", 128);
                require(unique.insert(s).second, "duplicate keyword");
                a.keywords.push_back(std::move(s));
            }
        }
        const auto& arts = obj.at("artifacts");
        require(arts.is_array() && !arts.empty() && arts.size() <= 2, "invalid artifacts");
        std::set<std::string> arches;
        for (const auto& art : arts) {
            fields(art, {"arch", "recipeType", "sha256", "size", "cn", "global"});
            Artifact x;
            x.arch = text(art, "arch", 32);
            x.recipeType = text(art, "recipeType", 32);
            require((x.arch == "x86_64-linux" || x.arch == "aarch64-linux") && arches.insert(x.arch).second,
                    "unsupported or duplicate architecture");
            require(x.recipeType == "nixpkgs-attr" || x.recipeType == "verified-deb-wrap" ||
                        x.recipeType == "verified-appimage-wrap",
                    "recipe not allowlisted");
            x.sha256 = text(art, "sha256", 64);
            require(pattern(x.sha256, "[a-f0-9]{64}"), "invalid SHA-256");
            require(x.sha256 != std::string(64, '0'), "zero digest rejected");
            x.size = integer(art, "size", 1ULL << 40);
            x.cn = urls(art.at("cn"));
            x.global = urls(art.at("global"));
            require(!x.cn.empty() || !x.global.empty(), "no artifact sources");
            const auto reviewed = reviewedSources(a.appId, x);
            for (const auto* list : {&x.cn, &x.global})
                for (const auto& u : *list) {
                    require(std::find(reviewed.begin(), reviewed.end(), u) != reviewed.end(),
                            "source must match reviewed app, recipe, revision and architecture");
                }
            a.artifacts.push_back(std::move(x));
        }
        v.catalog.apps.push_back(std::move(a));
    }
    return v;
}
void privateFile(int fd) {
    struct stat st{};
    require(fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 && st.st_uid == geteuid() &&
                (st.st_mode & 0022) == 0,
            "unsafe state/lock file permissions");
}
void persist(int dir, const std::string& bytes) {
    unsigned char random[16];
    require(RAND_bytes(random, sizeof(random)) == 1, "random failure");
    const auto name = ".catalog-state-" + hex(random, sizeof(random));
    Fd fd(openat(dir, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    try {
        std::size_t pos = 0;
        while (pos < bytes.size()) {
            const auto n = write(fd.n, bytes.data() + pos, bytes.size() - pos);
            if (n < 0 && errno == EINTR)
                continue;
            require(n > 0, "state write failed");
            pos += static_cast<std::size_t>(n);
        }
        require(fsync(fd.n) == 0, "state fsync failed");
        require(renameat(dir, name.c_str(), dir, "catalog-state.json") == 0, "state rename failed");
        require(fsync(dir) == 0, "state directory fsync failed");
    } catch (...) {
        unlinkat(dir, name.c_str(), 0);
        throw;
    }
}
} // namespace
namespace catalog_detail {
struct Verification {
    std::uint64_t version;
    std::vector<App> apps;
    std::string sha256, keyId;
    static void attest(Catalog& catalog, const std::string& hash, const PublicKey& key) {
        catalog.verification_ = std::make_shared<const Verification>(Verification{
            catalog.version, catalog.apps, hash,
            digest(std::string(reinterpret_cast<const char*>(key.data()), key.size()))});
    }
    static std::optional<Identity> identity(const Catalog& catalog) {
        const auto& receipt = catalog.verification_;
        if (!receipt || receipt->version != catalog.version || receipt->apps != catalog.apps)
            return std::nullopt;
        return Identity{receipt->version, receipt->sha256, receipt->keyId};
    }
};
std::optional<Identity> verifiedIdentity(const Catalog& catalog) {
    return Verification::identity(catalog);
}
Catalog validateBytes(const std::string& bytes, Clock::time_point now) {
    require(bytes.size() <= 2 * 1024 * 1024, "catalog size limit exceeded");
    return validate(parse(bytes), floor<seconds>(now)).catalog;
}
Catalog load(const std::filesystem::path& data, const std::filesystem::path& state, const PublicKey& key,
             Clock::time_point clockNow) {
    Fd dataFd(open(data.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    auto bytes = readAt(dataFd.n, "sample-catalog.json", 2 * 1024 * 1024);
    auto sig = readAt(dataFd.n, "sample-catalog.json.sig", 64);
    verify(bytes, sig, key); // No JSON semantics or state changes before exact-byte authentication.
    const auto now = floor<seconds>(clockNow);
    auto valid = validate(parse(bytes), now);
    const auto hash = digest(bytes);
    const bool created = !std::filesystem::exists(state);
    file_detail::directories(state);
    if (created)
        require(chmod(state.c_str(), 0700) == 0, "cannot secure state directory");
    Fd stateFd(open(state.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    struct stat st{};
    require(fstat(stateFd.n, &st) == 0 && st.st_uid == geteuid() && (st.st_mode & 0022) == 0,
            "unsafe state directory");
    Fd lock(openat(stateFd.n, "catalog.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600));
    privateFile(lock.n);
    while (flock(lock.n, LOCK_EX) < 0) {
        if (errno != EINTR)
            bad("state lock failed");
    }
    int old = openat(stateFd.n, "catalog-state.json", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    require(old >= 0 || errno == ENOENT, "cannot read prior state");
    if (old >= 0) {
        Fd fd(old);
        privateFile(fd.n);
        auto previous = parse(readFd(fd.n, 4096));
        fields(previous, {"version", "sha256", "lastSeen"});
        const auto version = integer(previous, "version");
        const auto sha = text(previous, "sha256", 64);
        require(pattern(sha, "[a-f0-9]{64}"), "corrupt saved digest");
        const auto last = integer(previous, "lastSeen");
        require(now.time_since_epoch().count() >= 0 &&
                    static_cast<std::uint64_t>(now.time_since_epoch().count()) >= last,
                "clock moved backwards");
        require(valid.catalog.version >= version, "catalog rollback rejected");
        require(valid.catalog.version != version || sha == hash,
                "same-version catalog equivocation rejected");
    }
    J saved = {
        {"version", valid.catalog.version}, {"sha256", hash}, {"lastSeen", now.time_since_epoch().count()}};
    persist(stateFd.n, saved.dump() + "\n");
    Verification::attest(valid.catalog, hash, key);
    return std::move(valid.catalog);
}
} // namespace catalog_detail
Catalog loadCatalog(const std::filesystem::path& data, const std::filesystem::path& state) {
    return catalog_detail::load(data, state, catalog_detail::trustAnchor, catalog_detail::Clock::now());
}
const Artifact* artifactFor(const App& app, const std::string& arch) {
    auto it = std::find_if(app.artifacts.begin(), app.artifacts.end(),
                           [&](const auto& a) { return a.arch == arch; });
    return it == app.artifacts.end() ? nullptr : &*it;
}
std::string hostArch() {
#if defined(__x86_64__)
    return "x86_64-linux";
#elif defined(__aarch64__) || defined(__arm64__)
    return "aarch64-linux";
#else
    return "unsupported";
#endif
}
} // namespace nh
