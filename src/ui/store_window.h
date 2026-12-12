#pragma once
#include "../core/store.h"
#include "../core/bundle.h"
#include "appearance.h"
#include <QMainWindow>
#include <functional>
#include <memory>
#include <thread>
#include <atomic>
#include <deque>
#include <set>
#include <optional>
#include <QStringList>
#include <QPointer>
class QVBoxLayout;
class QLineEdit;
class QLabel;
class QTimer;
namespace nh::ui {
// Dependency boundary also lets offscreen tests exercise actual widgets without Nix.
struct Services {
    std::function<Catalog()> catalog;
    std::function<std::map<std::string, std::string>()> installed;
    std::function<std::map<std::string, Task>()> tasks;
    std::function<void(const App&, Region)> install;
    std::function<void(const std::string&)> cancel, open;
    std::function<void(const std::string&, bool)> uninstall;
    std::function<std::vector<Probe>(const Artifact&, Region, std::stop_token)> probe;
    // Tests supply an explicit file because macOS ignores HOME for standard paths.
    std::filesystem::path preferencesFile;
    std::function<std::map<std::string, std::string>()> previousVersions;
    std::function<void(const std::string&, const std::string& expectedVersion)> restorePrevious;
    std::function<std::string(const Catalog&, const std::optional<MirrorCheck>&, const ProbeHistory&)> diagnostics;
    std::function<StorageUsage()> storageUsage;
    std::function<CleanupResult()> clearDownloadCache, removePreviousBackups;
    std::function<void(const Catalog&, const std::string&, Region, bool, const std::string&)> installVerified;
};
Services productionServices();
class StoreWindow : public QMainWindow {
  public:
    explicit StoreWindow(Services services = productionServices(), QWidget* parent = nullptr);
    ~StoreWindow() override;

  private:
    QString tr(const char* en, const char* zh) const;
    void build();
    void render();
    void settings();
    void filterControls(const Catalog&);
    void resetFilters();
    void restoreFocus(const QString&);
    bool eventFilter(QObject*, QEvent*) override;
    void bundleControls();
    void chooseBundle(bool exporting);
    void previewBundle(const QString&);
    void showBundlePreview(const Bundle&, const RestorePlan&, const Catalog&);
    void applyBundle(const Bundle&, std::set<std::string> consented, const RestorePlan& expected, const Catalog& previewCatalog);
    void saveBundleFile(const QString&);
    void bundleMessage(bool success, bool exporting);
    void updateBundleProgress();
    void detail(const App&);
    void load();
    void refresh();
    void install(const App&);
    void requestConsent(const App&, std::function<void(bool)>);
    bool canUpdate(const App&) const;
    bool canChange(const std::string&) const;
    void updateBanner();
    void startUpdates();
    void nextUpdate();
    void stopUpdates();
    void confirmRestore(const App&);
    void remove(const std::string&, bool clearSettings = false);
    void probeControls(const App&);
    void probe(const App&, bool recommend = false);
    void applyRecommendation();
    void persistProbeHistory();
    void storageControls();
    void refreshStorage();
    void updateStorage();
    void cleanStorage(bool backups);
    QString recommendationSummary() const;
    QString measuredResults() const;
    QString mirrorSummary() const;
    void updateMirrorSummary();
    void exportDiagnostics();
    void saveDiagnostics(const QString&);
    void diagnosticsMessage(bool success);
    void updateDiagnosticsAction();
    void run(std::function<void()> action, std::function<void(QString)> done);
    void error(const QString&);
    void savePreference(const char*, const QVariant&);
    Services api_;
    Catalog catalog_;
    std::map<std::string, std::string> installed_;
    std::map<std::string, Task> tasks_;
    std::map<std::string, std::string> previous_;
    std::set<std::string> restoring_, starting_;
    std::uint64_t taskRevision_{};
    std::deque<App> updateQueue_;
    std::string activeUpdate_;
    std::stop_source batchStop_;
    bool updating_{};
    int updateTotal_{}, updated_{}, skipped_{};
    QStringList failedUpdates_;
    Region batchRegion_{Region::Auto};
    QPointer<QWidget> bundleDialog_;
    bool bundleBusy_{};
    std::set<std::string> bundlePending_;
    int bundleRestored_{}, bundleFailed_{}, bundleSkipped_{};
    QPointer<QWidget> consentBox_;
    QPointer<QWidget> diagnosticsDialog_;
    std::optional<MirrorCheck> latestCheck_;
    bool diagnosticsSaving_{};
    ProbeHistory probeHistory_;
    std::optional<StorageUsage> storage_;
    bool storageLoading_{}, storageCleaning_{}, regionalResults_{};
    QString storageNotice_, probeResults_;
    QPointer<QWidget> storageDialog_, recommendationDialog_;
    struct Worker {
        std::shared_ptr<std::atomic_bool> finished;
        std::jthread thread;
    };
    std::vector<Worker> workers_;
    std::jthread probeWorker_;
    std::shared_ptr<std::atomic_bool> alive_;
    bool zh_{}, loading_{}, polling_{}, catalogValid_{}, probing_{};
    QString detailId_, detailReturnPage_{"discover"}, probeAppId_, preferencesFile_;
    Region region_{Region::Auto};
    Appearance appearance_{Appearance::Auto};
    struct Filters { QString query, category; };
    Filters discoverFilters_, myAppsFilters_;
    Filters& filters() { return page_ == "myapps" ? myAppsFilters_ : discoverFilters_; }
    QString page_{"discover"}, catalogError_, notice_;
    QWidget* root_{};
    QVBoxLayout* body_{};
    QLineEdit* search_{};
    QLabel* noticeLabel_{};
    QTimer* timer_{};
};
} // namespace nh::ui
