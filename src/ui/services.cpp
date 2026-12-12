#include "store_window.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
namespace nh::ui {
Services productionServices() {
    const auto state = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const auto cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    auto store = std::make_shared<Store>(state.toStdString(), cache.toStdString());
    QString dir = QDir(QCoreApplication::applicationDirPath()).filePath("../share/nixharbor/catalog");
    // Prefer the complete installed catalog; never override an invalid installed signature.
    if (!QFileInfo::exists(QDir(dir).filePath("sample-catalog.json"))) {
#ifdef NH_CATALOG_DIR
        dir = QString::fromUtf8(NH_CATALOG_DIR);
#endif
    }
    return {[dir, state] { return loadCatalog(dir.toStdString(), state.toStdString()); },
            [store] { return store->installed(); },
            [store] { return store->tasks(); },
            [store](const App& a, Region r) { store->install(a, r); },
            [store](const std::string& id) { store->cancel(id); },
            [store](const std::string& id) { store->open(id); },
            [store](const std::string& id, bool clean) { store->uninstall(id, clean); },
            [](const Artifact& a, Region r, std::stop_token stop) { return probeMirrors(a, r, stop); },
            {},
            [store] { return store->previousVersions(); },
            [store](const std::string& id, const std::string& version) { store->restorePrevious(id, version); },
            [store](const Catalog& c, const std::optional<MirrorCheck>& check, const ProbeHistory& history) {
                return store->diagnostics(c, check, history);
            },
            [store] { return store->storageUsage(); },
            [store] { return store->clearDownloadCache(); },
            [store] { return store->removePreviousBackups(); }};
}
} // namespace nh::ui
