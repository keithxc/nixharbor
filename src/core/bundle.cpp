#include "bundle.h"
#include "catalog_internal.h"
#include "store_internal.h"
#include <algorithm>
#include <regex>
#include <set>

namespace nh {
namespace {
using Json = nlohmann::json;
constexpr std::uint64_t maxInteger = 9007199254740991ULL;
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
std::string regionName(Region region) {
    switch (region) {
    case Region::Auto: return "auto";
    case Region::China: return "china";
    case Region::Global: return "global";
    }
    throw std::runtime_error("Invalid mirror preference");
}
bool architecture(const std::string& arch) {
    return arch == "x86_64-linux" || arch == "aarch64-linux" ||
           arch == "x86_64-darwin" || arch == "aarch64-darwin";
}
void validate(const Bundle& bundle) {
    require(bundle.catalogVersion > 0 && bundle.catalogVersion <= maxInteger, "Invalid bundle catalog version");
    require(bundle.track == "stable", "Unsupported bundle track");
    regionName(bundle.mirrorPreference);
    require(bundle.exportedAt >= 0 && bundle.exportedAt <= 4102444800LL, "Invalid bundle timestamp");
    require(!bundle.architecture || architecture(*bundle.architecture), "Invalid bundle architecture");
    require(bundle.appIds.size() <= 128, "Too many bundle applications");
    std::set<std::string> ids;
    static const std::regex appId("[a-z][a-z0-9]*(-[a-z0-9]+)*");
    for (const auto& id : bundle.appIds)
        require(id.size() <= 64 && std::regex_match(id, appId) && ids.insert(id).second,
                "Invalid or duplicate bundle application ID");
}
bool positiveInteger(const Json& value) {
    return value.is_number_integer() && value > 0 && value <= maxInteger;
}
struct Release {
    std::vector<unsigned long long> components, date;
    int stage{4};
    unsigned long long sequence{};
};
std::optional<Release> release(const std::string& value) {
    static const std::regex pattern(
        "v?([0-9]{1,6}(?:\\.[0-9]{1,6}){0,5})(?:-([0-9]{1,6}(?:-[0-9]{1,6}){0,2})|-(alpha|beta|rc|pre)(?:\\.?([0-9]{1,4}))?)?");
    std::smatch match;
    if (value.size() > 48 || !std::regex_match(value, match, pattern)) return std::nullopt;
    Release result;
    auto numbers = [](std::string text, char separator) {
        std::vector<unsigned long long> parts;
        std::size_t start = 0;
        do {
            const auto end = text.find(separator, start);
            parts.push_back(std::stoull(text.substr(start, end == std::string::npos ? end : end - start)));
            if (end == std::string::npos) break;
            start = end + 1;
        } while (true);
        return parts;
    };
    result.components = numbers(match[1], '.');
    if (match[2].matched) result.date = numbers(match[2], '-');
    if (match[3].matched) {
        result.stage = match[3] == "alpha" ? 0 : match[3] == "beta" ? 1 : match[3] == "pre" ? 2 : 3;
        if (match[4].matched) result.sequence = std::stoull(match[4]);
    }
    return result;
}
int numeric(std::vector<unsigned long long> a, std::vector<unsigned long long> b) {
    const auto count = std::max(a.size(), b.size());
    a.resize(count); b.resize(count);
    return a == b ? 0 : a < b ? -1 : 1;
}
} // namespace
std::optional<int> compareReleaseVersions(const std::string& a, const std::string& b) {
    if (a == b) return 0;
    const auto left = release(a), right = release(b);
    if (!left || !right) return std::nullopt;
    if (const auto result = numeric(left->components, right->components)) return result;
    if (left->stage != right->stage) return left->stage < right->stage ? -1 : 1;
    if (left->sequence != right->sequence) return left->sequence < right->sequence ? -1 : 1;
    return numeric(left->date, right->date);
}
std::string bundleSourceArchitecture() {
#ifdef __APPLE__
#if defined(__aarch64__) || defined(__arm64__)
    return "aarch64-darwin";
#else
    return "x86_64-darwin";
#endif
#else
    return hostArch();
#endif
}
Bundle makeBundle(const Catalog& catalog, const std::map<std::string, std::string>& installed,
                  Region mirror, std::int64_t timestamp, const std::string& arch) {
    require(catalog_detail::verifiedIdentity(catalog).has_value(), "Verified catalog required for bundle export");
    Bundle result{catalog.version, "stable", mirror, timestamp, arch, {}};
    for (const auto& [id, version] : installed) {
        require(store_detail::specs().contains(id), "Unrecognized installed application ID");
        result.appIds.push_back(id);
    }
    validate(result);
    return result;
}
std::string serializeBundle(const Bundle& bundle) {
    validate(bundle);
    auto ids = bundle.appIds;
    std::sort(ids.begin(), ids.end());
    Json result{{"schema_version", 1}, {"catalog_version", bundle.catalogVersion},
                {"track", bundle.track}, {"mirror_preference", regionName(bundle.mirrorPreference)},
                {"exported_at", bundle.exportedAt}, {"app_ids", ids}};
    if (bundle.architecture) result["architecture"] = *bundle.architecture;
    return result.dump(2) + "\n";
}
Bundle parseBundle(const std::string& bytes) {
    require(bytes.size() <= 1024 * 1024, "Bundle size limit exceeded");
    try {
        const auto value = store_detail::parseState(bytes);
        require(value.is_object(), "Bundle object required");
        const std::set<std::string> fields{"schema_version", "catalog_version", "track", "mirror_preference",
                                            "exported_at", "architecture", "app_ids"};
        for (const auto& [key, item] : value.items()) require(fields.contains(key), "Unrecognized bundle field");
        require(value.size() == (value.contains("architecture") ? 7 : 6), "Missing bundle field");
        require(value.at("schema_version").is_number_integer() && value.at("schema_version") == 1,
                "Unsupported bundle schema");
        require(positiveInteger(value.at("catalog_version")), "Invalid bundle catalog version");
        require(value.at("track").is_string() && value.at("mirror_preference").is_string() &&
                value.at("exported_at").is_number_integer() && value.at("exported_at") >= 0 &&
                value.at("exported_at") <= 4102444800LL && value.at("app_ids").is_array(), "Invalid bundle field type");
        Bundle result;
        result.catalogVersion = value.at("catalog_version").get<std::uint64_t>();
        result.track = value.at("track").get<std::string>();
        result.exportedAt = value.at("exported_at").get<std::int64_t>();
        const auto mirror = value.at("mirror_preference").get<std::string>();
        require(mirror == "auto" || mirror == "china" || mirror == "global", "Invalid mirror preference");
        result.mirrorPreference = mirror == "auto" ? Region::Auto : mirror == "china" ? Region::China : Region::Global;
        if (value.contains("architecture")) {
            require(value.at("architecture").is_string(), "Invalid bundle architecture type");
            result.architecture = value.at("architecture").get<std::string>();
        }
        for (const auto& id : value.at("app_ids")) {
            require(id.is_string(), "Invalid bundle application ID type");
            result.appIds.push_back(id.get<std::string>());
        }
        validate(result);
        std::sort(result.appIds.begin(), result.appIds.end());
        return result;
    } catch (...) { throw std::runtime_error("Invalid application bundle"); }
}
RestorePlan planRestore(const Bundle& bundle, const Catalog& catalog,
                        const std::map<std::string, std::string>& installed, const std::string& arch) {
    validate(bundle);
    require(catalog_detail::verifiedIdentity(catalog).has_value(), "Verified catalog required for restore");
    RestorePlan plan{{}, {}, catalog.version, bundle.mirrorPreference};
    if (!bundle.architecture) plan.warnings.push_back("source_architecture_missing");
    else if (*bundle.architecture != arch) plan.warnings.push_back("source_architecture_differs");
    if (bundle.catalogVersion != catalog.version) plan.warnings.push_back("catalog_version_differs");
    auto ids = bundle.appIds;
    std::sort(ids.begin(), ids.end());
    for (const auto& id : ids) {
        const auto current = installed.find(id);
        RestoreItem item{id, RestoreStatus::UnavailableInCatalog,
                         current == installed.end() ? "" : current->second, "", false, ""};
        const auto app = std::find_if(catalog.apps.begin(), catalog.apps.end(), [&](const App& a) { return a.appId == id; });
        if (app == catalog.apps.end()) item.warning = "application_missing";
        else {
            item.catalogVersion = app->version;
            item.requiresConsent = app->requiresConsent;
            if (!artifactFor(*app, arch)) item.warning = "architecture_unavailable";
            else if (current == installed.end()) item.status = RestoreStatus::Install;
            else {
                const auto comparison = compareReleaseVersions(current->second, app->version);
                item.status = comparison && *comparison < 0 ? RestoreStatus::UpgradeAvailable : RestoreStatus::AlreadyInstalled;
                if (!comparison) item.warning = "installed_version_order_unknown";
                else if (*comparison > 0) item.warning = "newer_installed_version_preserved";
            }
        }
        plan.items.push_back(std::move(item));
    }
    return plan;
}
const char* restoreStatusName(RestoreStatus status) {
    switch (status) {
    case RestoreStatus::Install: return "install";
    case RestoreStatus::AlreadyInstalled: return "already_installed";
    case RestoreStatus::UpgradeAvailable: return "upgrade_available";
    case RestoreStatus::UnavailableInCatalog: return "unavailable_in_catalog";
    }
    throw std::runtime_error("Invalid restore status");
}
std::string serializeRestorePlan(const RestorePlan& plan) {
    Json items = Json::array();
    for (const auto& item : plan.items)
        items.push_back(Json{{"app_id", item.appId}, {"status", restoreStatusName(item.status)},
                             {"installed_version", store_detail::safeVersion(item.installedVersion)},
                             {"catalog_version", store_detail::safeVersion(item.catalogVersion)},
                             {"requires_consent", item.requiresConsent}, {"warning", item.warning}});
    return Json{{"schema_version", 1}, {"catalog_version", plan.catalogVersion},
                {"mirror_preference", regionName(plan.mirrorPreference)}, {"warnings", plan.warnings},
                {"items", items}}.dump(2) + "\n";
}
} // namespace nh
