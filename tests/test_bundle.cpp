#include "core/bundle.h"
#include "core/catalog_internal.h"
#include "core/store_internal.h"
#include <openssl/evp.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace nh;
using namespace nh::store_detail;
using J = nlohmann::json;
int checks{};
void check(bool ok, const char* message) {
    ++checks;
    if (!ok) throw std::runtime_error(message);
}
template<class F> void rejects(F&& fn, const char* message) {
    bool rejected = false;
    try { fn(); } catch (const std::exception&) { rejected = true; }
    check(rejected, message);
}
std::string digest(const std::string& bytes) {
    unsigned char hash[32]; unsigned size{};
    check(EVP_Digest(bytes.data(), bytes.size(), hash, &size, EVP_sha256(), nullptr) == 1, "digest");
    std::ostringstream result;
    for (auto byte : hash) result << std::hex << std::setfill('0') << std::setw(2) << unsigned(byte);
    return result.str();
}
struct Fixture {
    fs::path root, data, state, cache, payload;
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{nullptr, EVP_PKEY_free};
    catalog_detail::PublicKey pub{};
    J source;
    std::atomic<int> fetches{}, builds{};
    std::atomic<bool> blocked{}, entered{};
    Fixture() {
        const auto* directory = std::getenv("MYGIT_TESTS_DIR");
        check(directory && *directory, "isolated test root required");
        auto pattern = (fs::canonical(directory) / "bundle-XXXXXX").string();
        check(mkdtemp(pattern.data()) != nullptr, "mkdtemp");
        root = fs::canonical(pattern);
        data = root / "catalog"; state = root / "state"; cache = root / "cache";
        for (const auto& path : {data, root / "home", root / "xdg-data", root / "config", root / "xdg-cache"}) safeDir(path);
        setenv("HOME", (root / "home").c_str(), 1);
        setenv("XDG_DATA_HOME", (root / "xdg-data").c_str(), 1);
        setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
        setenv("XDG_CACHE_HOME", (root / "xdg-cache").c_str(), 1);
        payload = root / "payload";
        atomicWrite(payload, "bundle verified payload");
        std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> context(
            EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr), EVP_PKEY_CTX_free);
        EVP_PKEY* raw{};
        check(context && EVP_PKEY_keygen_init(context.get()) == 1 && EVP_PKEY_keygen(context.get(), &raw) == 1, "keygen");
        key.reset(raw);
        std::size_t size = pub.size();
        check(EVP_PKEY_get_raw_public_key(key.get(), pub.data(), &size) == 1 && size == 32, "public key");
        source = J::parse(read(fs::path(NH_CATALOG_DIR) / "sample-catalog.json"));
        source["catalogVersion"] = 1;
        source["issuedAt"] = "2026-12-12T00:00:00Z";
        source["expiresAt"] = "2027-03-11T00:00:00Z";
        for (auto& app : source["apps"])
            for (auto& artifact : app["artifacts"]) {
                artifact["sha256"] = digest("bundle verified payload");
                artifact["size"] = 23;
            }
        Hooks hooks;
        hooks.linuxPlatform = true;
        hooks.nixExecutable = [] { return "/isolated-test/bin/nix"; };
        hooks.fetch = [this](const Artifact&, Region, const fs::path&, std::stop_token, Progress progress) {
            ++fetches; progress(23, 23); return payload;
        };
        hooks.execute = [this](const std::vector<std::string>& args, std::stop_token, bool detached) {
            check(!detached, "bundle never launches apps"); ++builds;
            const auto output = std::find(args.begin(), args.end(), "--out-link");
            const auto id = std::find(args.begin(), args.end(), "appId");
            check(output != args.end() && id != args.end(), "fixed command arguments");
            const auto target = root / ("result-" + nonce());
            safeDir(target / "bin");
            atomicWrite(target / "bin" / spec(*std::next(id)).bin, "fixture launcher");
            chmod((target / "bin" / spec(*std::next(id)).bin).c_str(), 0700);
            fs::create_directory_symlink(target, *std::next(output));
        };
        hooks.checkpoint = [this](const std::string& stage) {
            if (stage == "app-locked") {
                entered = true;
                while (blocked) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        setTestHooks(hooks);
    }
    Catalog catalog() {
        const auto bytes = source.dump();
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        check(context && EVP_DigestSignInit(context.get(), nullptr, nullptr, nullptr, key.get()) == 1, "sign init");
        std::string signature(64, '\0'); std::size_t size = signature.size();
        check(EVP_DigestSign(context.get(), reinterpret_cast<unsigned char*>(signature.data()), &size,
                            reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()) == 1, "sign");
        atomicWrite(data / "sample-catalog.json", bytes);
        atomicWrite(data / "sample-catalog.json.sig", signature);
        using namespace std::chrono;
        return catalog_detail::load(data, root / ("catalog-state-" + nonce()), pub,
                                   sys_days{year{2026} / 12 / 12} + hours{12});
    }
    ~Fixture() {
        blocked = false;
        setTestHooks({});
        std::error_code error;
        fs::remove_all(root, error);
    }
};
Task completed(Store& store, const std::string& id) {
    for (int i = 0; i < 1000; ++i) {
        const auto tasks = store.tasks();
        if (tasks.contains(id) && tasks.at(id).state != TaskState::Running) return tasks.at(id);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    throw std::runtime_error("task timeout");
}
const RestoreItem& item(const RestorePlan& plan, const std::string& id) {
    const auto found = std::find_if(plan.items.begin(), plan.items.end(), [&](const auto& row) { return row.appId == id; });
    check(found != plan.items.end(), "plan item missing"); return *found;
}
void formatTests(Fixture& fixture, const Catalog& catalog) {
    auto bundle = makeBundle(catalog, {{"vlc", "private secret version"}, {"qq", "123"}}, Region::China, 1797072000);
    const auto bytes = serializeBundle(bundle);
    check(bytes == serializeBundle(parseBundle(bytes)), "deterministic schema roundtrip");
    check(bytes.find("private") == std::string::npos && bytes.find("https:") == std::string::npos &&
          bytes.find(fixture.root.string()) == std::string::npos, "portable export privacy");
    check(J::parse(bytes).at("app_ids") == J::array({"qq", "vlc"}), "sorted IDs");
    rejects([&] { makeBundle(catalog, {{"private-token", "1"}}, Region::Auto, 1); }, "export known managed IDs only");
    auto invalid = [&](auto mutate) {
        auto value = J::parse(bytes); mutate(value);
        rejects([&] { parseBundle(value.dump()); }, "invalid bundle schema accepted");
    };
    invalid([](J& v) { v["schema_version"] = 1.0; });
    invalid([](J& v) { v["schema_version"] = true; });
    invalid([](J& v) { v["schema_version"] = 2; });
    invalid([](J& v) { v["catalog_version"] = -1; });
    invalid([](J& v) { v["catalog_version"] = 1.0; });
    invalid([](J& v) { v["catalog_version"] = 9007199254740992ULL; });
    invalid([](J& v) { v["track"] = "unstable"; });
    invalid([](J& v) { v["mirror_preference"] = 1; });
    invalid([](J& v) { v["mirror_preference"] = "https://private.example"; });
    invalid([](J& v) { v["exported_at"] = "2026-12-12"; });
    invalid([](J& v) { v["exported_at"] = 1.5; });
    invalid([](J& v) { v["exported_at"] = -1; });
    invalid([](J& v) { v["exported_at"] = 4102444801ULL; });
    invalid([](J& v) { v["architecture"] = nullptr; });
    invalid([](J& v) { v["architecture"] = "../../x86_64-linux"; });
    invalid([](J& v) { v["app_ids"] = "vlc"; });
    invalid([](J& v) { v["app_ids"] = J::array({"vlc", "vlc"}); });
    invalid([](J& v) { v["app_ids"] = J::array({12}); });
    for (const auto* id : {"../vlc", "/etc/passwd", "https://x", "$(id)", "VLC", "vlc\n", "vlc_foo", "vlc--foo", "-vlc", "vlc-"})
        invalid([&](J& v) { v["app_ids"] = J::array({id}); });
    invalid([](J& v) { v["app_ids"] = J::array({std::string(65, 'a')}); });
    invalid([](J& v) { v["unknown"] = "personal data"; });
    invalid([](J& v) { v["source_path"] = "/home/private"; });
    invalid([](J& v) { v["refs"] = J::array(); });
    invalid([](J& v) { v.erase("exported_at"); });
    auto duplicate = bytes; duplicate.insert(1, "\"schema_version\":1,");
    rejects([&] { parseBundle(duplicate); }, "duplicate root fields");
    rejects([&] { parseBundle(bytes + "{}"); }, "trailing document");
    rejects([&] { parseBundle(std::string(1024 * 1024 + 1, ' ')); }, "one MiB byte limit");
    rejects([&] { parseBundle(std::string(10000, '[') + "0" + std::string(10000, ']')); }, "nested JSON limit");
    rejects([&] { parseBundle("[1,2,3]"); }, "root object");
    auto missingArch = J::parse(bytes); missingArch.erase("architecture");
    const auto plan = planRestore(parseBundle(missingArch.dump()), catalog, {}, hostArch());
    check(plan.warnings == std::vector<std::string>{"source_architecture_missing"}, "missing architecture safe warning");
    const auto file = fixture.root / "bundle.json";
    saveBundle(file, bundle);
    check(serializeBundle(loadBundle(file)) == bytes, "safe file roundtrip");
    rejects([&] { saveBundle(file, bundle); }, "refuse existing export");
    check(serializeBundle(loadBundle(file)) == bytes, "no-clobber failure preserves complete original export");
    for (const auto& entry : fs::directory_iterator(fixture.root))
        check(!entry.path().filename().string().starts_with(".nixharbor-bundle-tmp-"),
              "bundle export cleans its owned staging file");
    const auto link = fixture.root / "link.json";
    fs::create_symlink(file, link);
    rejects([&] { loadBundle(link); }, "symlink bundle refused");
    rejects([&] { saveBundle(link, bundle); }, "symlink output refused");
    fs::create_hard_link(file, fixture.root / "hard.json");
    rejects([&] { loadBundle(file); }, "hardlinked bundle refused");
    fs::remove(fixture.root / "hard.json");
    check(mkfifo((fixture.root / "fifo").c_str(), 0600) == 0, "FIFO creation");
    rejects([&] { loadBundle(fixture.root / "fifo"); }, "FIFO refused without blocking");
    rejects([&] { loadBundle(fixture.root / "../bundle.json"); }, "parent traversal refused");
    atomicWrite(fixture.root / "large", std::string(1024 * 1024 + 1, ' '));
    rejects([&] { loadBundle(fixture.root / "large"); }, "large file refused");
}
void planningTests(Fixture& fixture, const Catalog& catalog) {
    Bundle bundle{catalog.version, "stable", Region::Global, 1, "x86_64-linux",
                  {"vlc", "qq", "gimp", "alacritty", "retired-editor"}};
    const std::map<std::string, std::string> installed{{"vlc", "1.0"}, {"qq", "3.2.35-2026-11-03"}, {"gimp", "9999.0"}};
    const auto plan = planRestore(parseBundle(serializeBundle(bundle)), catalog, installed, "aarch64-linux");
    check(item(plan, "vlc").status == RestoreStatus::UpgradeAvailable, "older installed app upgrades");
    check(item(plan, "qq").status == RestoreStatus::AlreadyInstalled && item(plan, "qq").requiresConsent, "same app skip and consent");
    check(item(plan, "gimp").status == RestoreStatus::AlreadyInstalled &&
          item(plan, "gimp").warning == "newer_installed_version_preserved", "newer installed app preserved");
    check(item(plan, "alacritty").status == RestoreStatus::Install, "missing app install");
    check(item(plan, "retired-editor").status == RestoreStatus::UnavailableInCatalog, "safe unknown app unavailable");
    check(plan.warnings == std::vector<std::string>{"source_architecture_differs"}, "architecture mismatch safe warning");
    check(plan.mirrorPreference == Region::Global, "mirror preference preserved");
    check(item(planRestore(bundle, catalog, {{"vlc", "secret-token"}}), "vlc").warning == "installed_version_order_unknown", "unknown version cannot downgrade");
    check(serializeRestorePlan(planRestore(bundle, catalog, {{"vlc", "secret-token"}})).find("secret-token") == std::string::npos,
          "plan output sanitizes versions");
    const auto unsupported = planRestore(bundle, catalog, installed, "riscv64-linux");
    check(item(unsupported, "vlc").status == RestoreStatus::UnavailableInCatalog &&
          item(unsupported, "vlc").warning == "architecture_unavailable", "destination architecture unavailable");
    auto changed = catalog; changed.apps[0].version = "99999";
    rejects([&] { planRestore(bundle, changed, {}); }, "mutated receipt rejected");
    rejects([&] { makeBundle(changed, {}, Region::Auto, 1); }, "export mutated receipt rejected");
    rejects([&] { planRestore(bundle, Catalog{1, catalog.apps}, {}); }, "forged catalog rejected");
    check(compareReleaseVersions("1.10", "1.9") == 1 && compareReleaseVersions("1.0", "1.0.0") == 0 &&
          compareReleaseVersions("1.0-rc1", "1.0") == -1 &&
          compareReleaseVersions("3.2.35-2026-11-03", "3.2.35-2026-10-31") == 1 &&
          !compareReleaseVersions("unknown", "1"), "conservative version comparison");
    (void)fixture;
}
void checkedStoreTests(Fixture& fixture, Catalog catalog) {
    Store store(fixture.state, fixture.cache);
    auto altered = catalog; altered.apps.front().version = "9999";
    rejects([&] { store.installVerified(altered, "vlc", Region::Auto); }, "verified install rejects mutations");
    rejects([&] { store.installVerified(Catalog{catalog.version, catalog.apps}, "vlc", Region::Auto); }, "verified install rejects forged receipt");
    rejects([&] { store.installVerified(catalog, "qq", Region::Auto); }, "licensed app requires consent");
    check(store.tasks().empty() && fixture.fetches == 0, "consent rejected before task mutation");
    store.installVerified(catalog, "vlc", Region::Global);
    check(completed(store, "vlc").state == TaskState::Installed && fixture.builds == 1, "verified install succeeds");
    const auto version = catalog.apps.front().version;
    store.installVerified(catalog, "vlc", Region::Global, false, "");
    check(completed(store, "vlc").state == TaskState::Installed && fixture.builds == 1 && fixture.fetches == 1,
          "repeated verified install is idempotent");
    auto higher = fixture.source;
    fixture.source["apps"][0]["version"] = "999.0";
    auto newer = fixture.catalog();
    store.installVerified(newer, "vlc", Region::Global, false, "0.1");
    check(completed(store, "vlc").state == TaskState::Paused && fixture.builds == 1, "stale preview rejected atomically");
    store.installVerified(newer, "vlc", Region::Global, false, version);
    check(completed(store, "vlc").state == TaskState::Installed && fixture.builds == 2, "checked upgrade succeeds");
    store.installVerified(catalog, "vlc", Region::Global, false, "999.0");
    check(completed(store, "vlc").state == TaskState::Paused && store.installed().at("vlc") == "999.0" && fixture.builds == 2,
          "checked apply refuses downgrade");
    store.installVerified(catalog, "qq", Region::China, true);
    check(completed(store, "qq").state == TaskState::Installed, "licensed app explicit consent succeeds");
    const auto beforeHistory = read(fixture.state / "diagnostic-history.json");
    const auto exported = makeBundle(catalog, store.installed(), Region::China, 1);
    const auto plan = planRestore(exported, catalog, store.installed());
    check(read(fixture.state / "diagnostic-history.json") == beforeHistory, "preview never writes migration history");
    const auto diagnostics = J::parse(store.diagnostics(catalog, std::nullopt));
    check(diagnostics.at("migration").at("exportable_apps") == 2 &&
          diagnostics.at("migration").at("current_catalog_plan").at("already_installed") == 2,
          "diagnostics migration aggregate reflects preserved local state");
    check(diagnostics.dump().find(fixture.root.string()) == std::string::npos &&
          diagnostics.at("migration").dump().find("vlc") == std::string::npos &&
          diagnostics.at("migration").dump().find("qq") == std::string::npos, "migration diagnostic privacy");
    check(J::parse(store.diagnostics(Catalog{}, std::nullopt)).at("migration").is_null(), "unverified migration diagnostics unavailable");
    fixture.source = higher;
    (void)plan;
}
}
int main() {
    try {
        Fixture fixture;
        const auto catalog = fixture.catalog();
        formatTests(fixture, catalog);
        planningTests(fixture, catalog);
        checkedStoreTests(fixture, catalog);
        std::cout << "bundle: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "bundle test failed: " << error.what() << '\n';
        return 1;
    }
}
