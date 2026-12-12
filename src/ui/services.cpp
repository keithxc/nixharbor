#include "store_window.h"
#include "../core/bundle_paths.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
namespace nh::ui {
Services productionServices() {
    const auto paths = productionApplicationPaths(QCoreApplication::applicationFilePath().toStdString());
    const auto state = QString::fromStdString(paths.state.string());
    auto store = std::make_shared<Store>(paths.state, paths.cache);
    const auto dir = QString::fromStdString(paths.catalog.string());
    return {[dir, state] { return loadCatalog(dir.toStdString(), state.toStdString()); },
            [store] { return store->installed(); },
            [store] { return store->tasks(); },
            [store](const App& a, Region r) { store->install(a, r); },
            [store](const std::string& id) { store->cancel(id); },
            [store](const std::string& id) { store->open(id); },
            [store](const std::string& id, bool clean) { store->uninstall(id, clean); },
            [](const Artifact& a, Region r, std::stop_token stop) { return probeMirrors(a, r, stop); },
            paths.preferences,
            [store] { return store->previousVersions(); },
            [store](const std::string& id, const std::string& version) { store->restorePrevious(id, version); },
            [store](const Catalog& c, const std::optional<MirrorCheck>& check, const ProbeHistory& history) {
                return store->diagnostics(c, check, history);
            },
            [store] { return store->storageUsage(); },
            [store] { return store->clearDownloadCache(); },
            [store] { return store->removePreviousBackups(); },
            [store](const Catalog& c, const std::string& id, Region r, bool consent, const std::string& baseline) {
                store->installVerified(c, id, r, consent, baseline);
            }};
}
} // namespace nh::ui
