#include "store_internal.h"
#include "catalog_internal.h"
#include "filesystem_internal.h"
#include "bundle.h"
#include <algorithm>
#include <regex>

namespace nh::store_detail {
namespace {
constexpr std::size_t historyLimit = 64;
Json sanitizedEvent(const Json& value) {
    if (!value.is_object() || !value.contains("appId") || !value.at("appId").is_string() ||
        !specs().contains(value.at("appId").get<std::string>()) ||
        !value.contains("operation") || !value.at("operation").is_string() ||
        !value.contains("outcome") || !value.at("outcome").is_string() ||
        !value.contains("timestamp") || !value.at("timestamp").is_number_integer() ||
        value.at("timestamp") < 0 || value.at("timestamp") > 4102444800ULL)
        return nullptr;
    const auto op = value.at("operation").get<std::string>();
    const auto outcome = value.at("outcome").get<std::string>();
    if ((op != "install" && op != "upgrade" && op != "restore" && op != "uninstall") ||
        (outcome != "succeeded" && outcome != "failed" && outcome != "cancelled"))
        return nullptr;
    return Json{{"appId", value.at("appId")}, {"operation", op}, {"outcome", outcome},
                {"timestamp", value.at("timestamp")},
                {"version", safeVersion(value.value("version", Json(nullptr)))}};
}
Json records(const fs::path& state) {
    Json result = Json::array();
    try {
        const auto file = state / "diagnostic-history.json";
        file_detail::plainFile(file);
        if (!fs::exists(file))
            return result;
        const auto saved = parseState(file_detail::read(file, 64 * 1024));
        if (!saved.is_object() || saved.value("schemaVersion", Json()) != 1 ||
            !saved.contains("records") || !saved.at("records").is_array())
            return result;
        const auto& items = saved.at("records");
        const auto start = items.size() > historyLimit ? items.size() - historyLimit : 0;
        for (std::size_t i = start; i < items.size(); ++i) {
            const auto& item = items[i];
            auto clean = sanitizedEvent(item);
            if (clean.is_null() || !item.contains("transaction") || !item.at("transaction").is_string())
                continue;
            const auto tx = item.at("transaction").get<std::string>();
            if (tx.empty() || tx.size() > 128 || tx.find_first_not_of("0123456789-") != std::string::npos)
                continue;
            clean["transaction"] = tx;
            result.push_back(std::move(clean));
        }
    } catch (...) {
        // Missing, corrupt or unsafe diagnostic metadata cannot break a store.
    }
    return result;
}
Json availableBytes(const fs::path& path) {
    std::error_code ec;
    const auto info = fs::space(path, ec);
    return ec || info.available == static_cast<std::uintmax_t>(-1) ? Json(nullptr) : Json(info.available);
}
Json mirrorSummary(const std::optional<MirrorCheck>& check) {
    if (!check || !specs().contains(check->appId))
        return nullptr;
    const char* region = nullptr;
    switch (check->region) {
    case Region::Auto: region = "auto"; break;
    case Region::China: region = "china"; break;
    case Region::Global: region = "global"; break;
    default: return nullptr;
    }
    // Production catalogs allow at most eight sources per region. Bound work
    // even for an externally constructed MirrorCheck; never inspect its URLs.
    const auto total = std::min<std::size_t>(check->results.size(), 16);
    std::size_t reachable = 0, measured = 0;
    double sum = 0, minimum = 0, maximum = 0;
    for (std::size_t i = 0; i < total; ++i) {
        const auto& probe = check->results[i];
        if (!probe.reachable)
            continue;
        ++reachable;
        if (probe.milliseconds < 0 || probe.milliseconds > 600000)
            continue;
        const auto ms = static_cast<double>(probe.milliseconds);
        minimum = measured ? std::min(minimum, ms) : ms;
        maximum = std::max(maximum, ms);
        sum += ms;
        ++measured;
    }
    return Json{{"appId", check->appId}, {"region", region}, {"total", total}, {"reachable", reachable},
                {"truncated", check->results.size() > total},
                {"latencyMs", {{"samples", measured}, {"min", measured ? Json(minimum) : Json(nullptr)},
                               {"max", measured ? Json(maximum) : Json(nullptr)},
                               {"mean", measured ? Json(sum / measured) : Json(nullptr)}}}};
}
Json mirrorHistory(const ProbeHistory& history) {
    Json recommended = nullptr;
    if (history.recommended == Region::China)
        recommended = "china";
    else if (history.recommended == Region::Global)
        recommended = "global";
    const Json completed = history.completedAt > 0 && history.completedAt <= 4102444800LL
        ? Json(history.completedAt) : Json(nullptr);
    // Preferences data can export only a bounded timestamp and two enum values.
    if (completed.is_null())
        recommended = nullptr;
    return Json{{"completedAt", completed}, {"recommendedRegion", recommended}};
}
} // namespace
Json safeVersion(const Json& value) {
    if (!value.is_string())
        return nullptr;
    const auto version = value.get<std::string>();
    // A generic token allowlist admits API keys. Accept only numeric release
    // components, numeric vendor dates, and a small fixed prerelease vocabulary.
    static const std::regex release(
        "v?[0-9]{1,6}(\\.[0-9]{1,6}){0,5}(-([0-9]{1,6}(-[0-9]{1,6}){0,2}|"
        "(alpha|beta|rc|pre)(\\.?[0-9]{1,4})?))?");
    return version.size() <= 48 && std::regex_match(version, release) ? Json(version) : Json(nullptr);
}
Json event(const std::string& id, const char* operation, const char* outcome, const Json& version) {
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return sanitizedEvent(Json{{"appId", id}, {"operation", operation}, {"outcome", outcome},
                               {"version", version}, {"timestamp", seconds}});
}
Json recentEvents(const fs::path& state) {
    auto result = records(state);
    for (auto& item : result)
        item.erase("transaction");
    return result;
}
void recordEvent(const fs::path& state, const std::string& transaction, const Json& value) noexcept {
    try {
        auto clean = sanitizedEvent(value);
        if (clean.is_null())
            return;
        auto items = records(state);
        for (const auto& item : items)
            if (item.at("transaction") == transaction)
                return; // Recovery after a crash must not duplicate the event.
        clean["transaction"] = transaction;
        if (items.size() == historyLimit)
            items.erase(items.begin());
        items.push_back(std::move(clean));
        atomicWrite(state / "diagnostic-history.json", Json{{"schemaVersion", 1}, {"records", items}}.dump());
    } catch (...) {
        // A completed install/restore/uninstall stays completed on logging I/O failure.
    }
}
void recordFailure(const fs::path& state, const std::string& id, const std::string& version,
                   bool cancelled) noexcept {
    try {
        if (!specs().contains(id))
            return;
        Lock guard(state / "store.lock");
        const auto current = manifest(state);
        recordEvent(state, nonce(), event(id, current.at("apps").contains(id) ? "upgrade" : "install",
                                         cancelled ? "cancelled" : "failed", version));
    } catch (...) {
    }
}
} // namespace nh::store_detail

namespace nh {
std::string Store::diagnostics(const Catalog& catalog, const std::optional<MirrorCheck>& mirrors,
                               const ProbeHistory& history) const {
    using namespace store_detail;
    try {
        Lock guard(impl->state / "store.lock");
        Json installed = nullptr;
        std::map<std::string, std::string> managed;
        try {
            const bool recovered = recover(impl->state, impl->menu);
            const auto current = manifest(impl->state);
            if (recovered)
                pruneRoots(impl->state, current);
            Json entries = Json::array();
            for (const auto& [id, entry] : current.at("apps").items()) {
                managed.emplace(id, entry.at("version").get<std::string>());
                entries.push_back(Json{{"appId", id}, {"version", safeVersion(entry.at("version"))},
                    {"previousVersion", entry.contains("previous")
                        ? safeVersion(entry.at("previous").at("version")) : Json(nullptr)}});
            }
            installed = std::move(entries);
        } catch (...) {
            // Unavailable differs from a known empty manifest. Keep other
            // diagnostics useful without exposing private contents or errors.
        }
        Json identity{{"catalogVersion", nullptr}, {"sha256", nullptr}, {"keyId", nullptr}};
        if (const auto verified = catalog_detail::verifiedIdentity(catalog))
            identity = Json{{"catalogVersion", verified->version}, {"sha256", verified->sha256},
                            {"keyId", verified->keyId}};
        Json migration = nullptr;
        if (!installed.is_null() && catalog_detail::verifiedIdentity(catalog)) {
            const auto portable = makeBundle(catalog, managed, Region::Auto, 0);
            const auto plan = planRestore(portable, catalog, managed);
            std::map<std::string, std::size_t> counts{{"install", 0}, {"already_installed", 0},
                {"upgrade_available", 0}, {"unavailable_in_catalog", 0}};
            for (const auto& item : plan.items) ++counts.at(restoreStatusName(item.status));
            migration = Json{{"schema_version", 1}, {"exportable_apps", portable.appIds.size()},
                             {"current_catalog_plan", counts}};
        }
        return Json{{"schemaVersion", 1}, {"catalog", identity}, {"installed", installed},
                    {"disk", {{"dataAvailableBytes", availableBytes(impl->state)},
                              {"cacheAvailableBytes", availableBytes(impl->cache)}}},
                    {"mirrorCheck", mirrorSummary(mirrors)},
                    {"mirrorHistory", mirrorHistory(history)},
                    {"migration", migration},
                    {"transactions", recentEvents(impl->state)}}.dump(2);
    } catch (...) {
        // Even filesystem exceptions can embed private paths. Expose one fixed error.
        throw std::runtime_error("Diagnostics unavailable");
    }
}
} // namespace nh
