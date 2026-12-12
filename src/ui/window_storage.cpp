#include "store_window.h"
#include "adaptive_ui.h"
#include <QAbstractButton>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>
namespace nh::ui {
namespace {
QString bytes(std::uint64_t amount, bool zh) {
    const QLocale locale(zh ? "zh_CN" : "en_US");
    const auto exact = locale.toString(static_cast<qulonglong>(amount));
    if (amount < 1024)
        return exact + (zh ? " 字节" : " bytes");
    const double divisor = amount < 1024 * 1024 ? 1024. : amount < 1024ULL * 1024 * 1024 ? 1048576. : 1073741824.;
    const auto unit = amount < 1024 * 1024 ? " KiB" : amount < 1024ULL * 1024 * 1024 ? " MiB" : " GiB";
    return locale.toString(amount / divisor, 'f', 2) + unit + " (" + exact + (zh ? " 字节)" : " bytes)");
}
}
void StoreWindow::storageControls() {
    auto* section = text(tr("Storage", "存储空间"), "heading");
    section->setObjectName("storage_heading");
    body_->addWidget(section);
    for (const auto* name : {"storage_cache", "storage_previous", "storage_active", "storage_note", "storage_result"}) {
        auto* label = text({}, "muted");
        label->setObjectName(name);
        body_->addWidget(label);
    }
    // Keep the flow's controls inside a widget so Settings rebuilds retire the
    // complete section, including widgets owned by the nested layout.
    auto* controlsWidget = new QWidget;
    auto* controls = new FlowLayout(controlsWidget);
    body_->addWidget(controlsWidget);
    for (const bool backups : {false, true}) {
        auto* button = new QPushButton(backups ? tr("Remove previous-version backups…", "清理旧版本备份…")
                                              : tr("Clear download cache", "清理下载缓存"));
        button->setObjectName(backups ? "remove_backups" : "clear_cache");
        controls->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, backups] { cleanStorage(backups); });
    }
    auto* refresh = new QPushButton(tr("Refresh storage", "刷新空间用量"));
    refresh->setObjectName("refresh_storage");
    controls->addWidget(refresh);
    connect(refresh, &QPushButton::clicked, this, [this] { refreshStorage(); });
    updateStorage();
    if (!storage_ && !storageLoading_ && api_.storageUsage)
        refreshStorage();
}
void StoreWindow::updateStorage() {
    auto set = [this](const char* name, const QString& value) {
        const auto labels = root_->findChildren<QLabel*>(name);
        if (!labels.empty()) {
            auto* label = labels.back();
            label->setText(value);
            label->setVisible(!value.isEmpty());
        }
    };
    const auto unknown = storageLoading_ ? tr("Measuring…", "正在统计…") : tr("Not available", "暂不可用");
    set("storage_cache", tr("Download cache: %1", "下载缓存：%1").arg(storage_ ? bytes(storage_->cacheBytes, zh_) : unknown));
    set("storage_active", tr("Current apps: %1", "当前应用：%1")
                              .arg(storage_ && storage_->activeClosureBytes ? bytes(*storage_->activeClosureBytes, zh_) : unknown));
    set("storage_previous", tr("Old version backups: %1", "旧版本备份：%1")
                                .arg(storage_ && storage_->previousClosureBytes ? bytes(*storage_->previousClosureBytes, zh_) : unknown));
    auto note = tr("App sizes are logical sizes, including dependencies, and may differ from disk space used. Shared files count with current apps. Removing backups gives up restore points; Nix may free their files later. Personal files stay in place.",
                   "应用显示包含依赖的逻辑大小，与实际磁盘占用可能不同；共享文件计入当前应用。移除备份后将无法恢复旧版本；Nix 可能稍后才释放文件。个人文件会保留。");
    if (storage_)
        note += "\n" + tr("Local app records: current %1 · backups %2", "本地应用记录：当前 %1 · 备份 %2")
                           .arg(bytes(storage_->activeBytes, zh_), bytes(storage_->previousBytes, zh_));
    set("storage_note", note);
    set("storage_result", storageNotice_);
    for (const auto* name : {"clear_cache", "remove_backups", "refresh_storage"})
        for (auto* button : root_->findChildren<QPushButton*>(name))
            if (button->isVisibleTo(root_)) {
                const bool available = QString(name) == "clear_cache" ? bool(api_.clearDownloadCache)
                                       : QString(name) == "remove_backups" ? bool(api_.removePreviousBackups)
                                                                           : bool(api_.storageUsage);
                button->setEnabled(available && !storageLoading_ && !storageCleaning_);
            }
}
void StoreWindow::refreshStorage() {
    if (storageLoading_ || storageCleaning_ || !api_.storageUsage)
        return;
    storageLoading_ = true;
    updateStorage();
    const auto fn = api_.storageUsage;
    auto result = std::make_shared<StorageUsage>();
    run([fn, result] { *result = fn(); }, [this, result](QString failure) {
        storageLoading_ = false;
        if (failure.isEmpty())
            storage_ = *result;
        else
            storageNotice_ = tr("Could not measure storage. Try refreshing.", "暂时无法统计空间，请尝试刷新。");
        updateStorage();
    });
}
void StoreWindow::cleanStorage(bool backups) {
    if (storageCleaning_ || storageLoading_ || storageDialog_)
        return;
    if (backups) {
        auto* box = new QMessageBox(QMessageBox::Question, tr("Remove old backups?", "移除旧版本备份？"),
                                    tr("You will no longer be able to restore these previous app versions. Current apps and personal files stay in place. Nix may free unused files later.",
                                       "移除后将无法恢复这些应用的上一版本。当前应用和个人文件会保留。Nix 可能稍后才释放不再使用的文件。"),
                                    QMessageBox::Yes | QMessageBox::Cancel, this);
        box->setObjectName("remove_backups_confirmation");
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->button(QMessageBox::Yes)->setText(tr("Remove backups", "移除备份"));
        box->button(QMessageBox::Cancel)->setText(tr("Keep backups", "保留备份"));
        box->setDefaultButton(QMessageBox::Cancel);
        box->setEscapeButton(QMessageBox::Cancel);
        storageDialog_ = box;
        connect(box, &QMessageBox::finished, this, [this, box] {
            storageDialog_.clear();
            if (box->standardButton(box->clickedButton()) == QMessageBox::Yes) {
                // Run the same path after confirmation, without opening a second dialog.
                storageCleaning_ = true;
                updateStorage();
                const auto fn = api_.removePreviousBackups;
                auto result = std::make_shared<CleanupResult>();
                run([fn, result] { *result = fn(); }, [this, result](QString failure) {
                    storageCleaning_ = false;
                    storageNotice_ = failure.isEmpty()
                        ? tr("Removed %1 backups. Freed locally: %2. Busy items kept: %3.", "已移除 %1 份备份。本地释放：%2。保留 %3 个使用中的项目。")
                              .arg(result->removed).arg(bytes(result->reclaimedBytes, zh_)).arg(result->busy)
                        : tr("Could not remove backups. Please try again.", "未能移除备份，请重试。");
                    refreshStorage();
                    refresh();
                });
            }
        });
        box->open();
        return;
    }
    if (!api_.clearDownloadCache)
        return;
    storageCleaning_ = true;
    storageNotice_ = tr("Clearing cache…", "正在清理缓存…");
    updateStorage();
    const auto fn = api_.clearDownloadCache;
    auto result = std::make_shared<CleanupResult>();
    run([fn, result] { *result = fn(); }, [this, result](QString failure) {
        storageCleaning_ = false;
        storageNotice_ = failure.isEmpty()
            ? tr("Freed %1 from download cache. Busy items kept: %2.", "已释放下载缓存 %1。保留 %2 个使用中的项目。")
                  .arg(bytes(result->reclaimedBytes, zh_)).arg(result->busy)
            : tr("Could not clear the cache. Please try again.", "未能清理缓存，请重试。");
        refreshStorage();
    });
}
} // namespace nh::ui
