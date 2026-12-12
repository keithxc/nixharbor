#include "bundle_cli.h"
#include "core/bundle.h"
#include "core/bundle_paths.h"
#include "core/store.h"
#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <ostream>
#include <set>
#include <stdexcept>
#include <thread>

namespace nh::bundle_cli {
namespace {
struct Options {
    std::string command;
    std::filesystem::path bundle, output;
    std::optional<Region> mirror;
    bool apply{}, dryRun{};
    std::set<std::string> consent, selected;
};
constexpr auto help =
    "NixHarbor portable app migration (verified catalog, Linux installation)\n"
    "  nixharbor-cli export-bundle --output FILE [--mirror auto|china|global]\n"
    "  nixharbor-cli plan-restore --bundle FILE\n"
    "  nixharbor-cli restore-bundle --bundle FILE --dry-run|--apply\n"
    "    [--select APP_ID ...] [--consent APP_ID ...]\n"
    "Bundle files contain app IDs and mirror preference, never personal app data.\n"
    "Each --select or --consent flag takes one ID; repeat the flag for more IDs.\n"
    "License consent is required for each selected licensed app before --apply.\n";
Options parse(const std::vector<std::string>& args) {
    if (args.empty()) throw std::runtime_error("Missing command; use --help");
    Options options;
    options.command = args.front();
    if (options.command != "export-bundle" && options.command != "plan-restore" && options.command != "restore-bundle")
        throw std::runtime_error("Unknown command; use --help");
    std::set<std::string> seen;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto key = args[i];
        if (key != "--select" && key != "--consent" && !seen.insert(key).second)
            throw std::runtime_error("Duplicate option");
        if (key == "--apply" || key == "--dry-run") {
            if (options.command != "restore-bundle") throw std::runtime_error("Invalid option for command");
            if (key == "--apply") options.apply = true;
            else options.dryRun = true;
            continue;
        }
        if (++i == args.size() || args[i].empty() || args[i].starts_with("--"))
            throw std::runtime_error("Missing option value");
        const auto& value = args[i];
        if (key == "--output" && options.command == "export-bundle") options.output = value;
        else if (key == "--bundle" && options.command != "export-bundle") options.bundle = value;
        else if (key == "--mirror" && options.command == "export-bundle") {
            if (value != "auto" && value != "china" && value != "global") throw std::runtime_error("Invalid mirror preference");
            options.mirror = value == "auto" ? Region::Auto : value == "china" ? Region::China : Region::Global;
        } else if ((key == "--select" || key == "--consent") && options.command == "restore-bundle") {
            auto& target = key == "--select" ? options.selected : options.consent;
            if (!target.insert(value).second) throw std::runtime_error("Duplicate application selection or consent");
        } else throw std::runtime_error("Unknown option or invalid option for command");
    }
    if (options.command == "export-bundle" ? options.output.empty() : options.bundle.empty())
        throw std::runtime_error("Required file option missing");
    if (options.command == "restore-bundle" && options.apply == options.dryRun)
        throw std::runtime_error("Choose exactly one of --dry-run or --apply");
    return options;
}
bool actionable(const RestoreItem& item) {
    return item.status == RestoreStatus::Install || item.status == RestoreStatus::UpgradeAvailable;
}
void validateSelection(const Options& options, const RestorePlan& plan) {
    auto contains = [&](const std::string& id) {
        return std::any_of(plan.items.begin(), plan.items.end(), [&](const RestoreItem& item) { return item.appId == id; });
    };
    for (const auto& id : options.selected)
        if (!contains(id)) throw std::runtime_error("Selected application is absent from bundle");
    for (const auto& id : options.consent)
        if (!contains(id) || (!options.selected.empty() && !options.selected.contains(id)))
            throw std::runtime_error("Consent does not match a selected bundle application");
    // Preflight the entire batch: a later missing consent cannot leave an
    // earlier app installed as an accidental side effect of an invalid command.
    if (options.apply)
        for (const auto& item : plan.items)
            if (actionable(item) && (options.selected.empty() || options.selected.contains(item.appId)) &&
                item.requiresConsent && !options.consent.contains(item.appId))
                throw std::runtime_error("Explicit --consent APP_ID required for each selected licensed app");
}
}
int run(const std::vector<std::string>& args, std::ostream& out, std::ostream& error,
        const std::filesystem::path& executable) {
    try {
        if (args == std::vector<std::string>{"--help"} || args == std::vector<std::string>{"help"}) {
            out << help; return 0;
        }
        const auto options = parse(args);
        // Read untrusted import bytes before opening any store directories.
        const auto bundle = options.bundle.empty() ? Bundle{} : loadBundle(options.bundle);
        const auto paths = productionApplicationPaths(executable);
        const auto catalog = loadCatalog(paths.catalog, paths.state);
        Store store(paths.state, paths.cache);
        if (options.command == "export-bundle") {
            const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto result = makeBundle(catalog, store.installed(),
                options.mirror.value_or(savedMirrorPreference(paths.preferences)), seconds);
            saveBundle(options.output, result);
            out << serializeBundle(result);
            return 0;
        }
        const auto plan = planRestore(bundle, catalog, store.installed());
        validateSelection(options, plan);
        if (!options.apply) {
            out << serializeRestorePlan(plan);
            return 0;
        }
        using Json = nlohmann::json;
        Json results = Json::array();
        bool failed = false;
        for (const auto& item : plan.items) {
            if (!actionable(item) || (!options.selected.empty() && !options.selected.contains(item.appId))) {
                results.push_back(Json{{"app_id", item.appId}, {"outcome", "skipped"},
                                       {"status", restoreStatusName(item.status)}});
                continue;
            }
            try {
                store.installVerified(catalog, item.appId, plan.mirrorPreference,
                                      options.consent.contains(item.appId), item.installedVersion);
                Task task;
                do {
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                    const auto tasks = store.tasks();
                    const auto found = tasks.find(item.appId);
                    if (found == tasks.end()) throw std::runtime_error("Restore task unavailable");
                    task = found->second;
                } while (task.state == TaskState::Running);
                if (task.state != TaskState::Installed) throw std::runtime_error("Restore task failed");
                results.push_back(Json{{"app_id", item.appId}, {"outcome", "installed"}});
            } catch (...) {
                failed = true;
                results.push_back(Json{{"app_id", item.appId}, {"outcome", "failed"}});
            }
        }
        out << Json{{"schema_version", 1}, {"applied", true}, {"success", !failed}, {"results", results}}.dump(2) << '\n';
        return failed ? 1 : 0;
    } catch (const std::exception& exception) {
        // Core filesystem and transport exceptions may carry private paths.
        // Emit one fixed boundary message; argument validation has no side effects.
        error << "NixHarbor migration command failed. Check arguments, bundle, verified catalog, consent and application state.\n";
        return 1;
    }
}
} // namespace nh::bundle_cli
