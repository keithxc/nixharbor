#pragma once
#include "../core/store.h"
#include "appearance.h"
#include <QMainWindow>
#include <functional>
#include <memory>
#include <thread>
#include <atomic>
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
    void detail(const App&);
    void load();
    void refresh();
    void install(const App&);
    void remove(const std::string&, bool clearSettings = false);
    void probeControls(const App&);
    void probe(const App&);
    void run(std::function<void()> action, std::function<void(QString)> done);
    void error(const QString&);
    void savePreference(const char*, const QVariant&);
    Services api_;
    Catalog catalog_;
    std::map<std::string, std::string> installed_;
    std::map<std::string, Task> tasks_;
    struct Worker {
        std::shared_ptr<std::atomic_bool> finished;
        std::jthread thread;
    };
    std::vector<Worker> workers_;
    std::jthread probeWorker_;
    std::shared_ptr<std::atomic_bool> alive_;
    bool zh_{}, loading_{}, polling_{}, catalogValid_{}, probing_{};
    QString detailId_, probeAppId_, preferencesFile_;
    Region region_{Region::Auto};
    Appearance appearance_{Appearance::Auto};
    QString page_{"discover"}, category_, query_, catalogError_, notice_;
    QWidget* root_{};
    QVBoxLayout* body_{};
    QLineEdit* search_{};
    QLabel* noticeLabel_{};
    QTimer* timer_{};
};
} // namespace nh::ui
