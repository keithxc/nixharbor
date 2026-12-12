#include "store_window.h"
#include <QLabel>
#include <QPushButton>
#include <algorithm>
#include <stdexcept>
namespace nh::ui {
void StoreWindow::applyBundle(const Bundle& bundle, std::set<std::string> consented, const RestorePlan& expected, const Catalog& previewCatalog) {
    if (bundleBusy_ || updating_ || !api_.installVerified)
        return;
    bundleBusy_ = true;
    bundleRestored_ = bundleFailed_ = bundleSkipped_ = 0;
    auto catalog = api_.catalog;
    auto installed = api_.installed;
    auto tasks = api_.tasks;
    auto submit = api_.installVerified;
    auto queued = std::make_shared<std::set<std::string>>();
    auto failures = std::make_shared<int>(0);
    auto skipped = std::make_shared<int>(0);
    // Reserve all IDs before yielding. A second click or ordinary action cannot
    // submit an overlapping transaction while the fresh plan is being checked.
    auto reserved = std::make_shared<std::set<std::string>>();
    for (const auto& id : bundle.appIds)
        if (!starting_.contains(id) && !restoring_.contains(id)) {
            starting_.insert(id);
            reserved->insert(id);
        }
    render();
    run([bundle, expected, previewCatalog, consented, catalog, installed, tasks, submit, queued, reserved, failures, skipped] {
        const auto current = catalog();
        if (current.version != expected.catalogVersion || current.apps != previewCatalog.apps)
            throw std::runtime_error("Collection changed; review again");
        const auto active = tasks();
        const auto plan = planRestore(bundle, current, installed());
        for (const auto& item : plan.items) {
            const auto preview = std::find_if(expected.items.begin(), expected.items.end(), [&](const RestoreItem& old) { return old.appId == item.appId; });
            const auto task = active.find(item.appId);
            if ((item.status != RestoreStatus::Install && item.status != RestoreStatus::UpgradeAvailable) ||
                preview == expected.items.end() || preview->status != item.status ||
                preview->installedVersion != item.installedVersion || preview->catalogVersion != item.catalogVersion ||
                preview->requiresConsent != item.requiresConsent || !reserved->contains(item.appId) ||
                (task != active.end() && task->second.state == TaskState::Running)) {
                ++*skipped;
                continue;
            }
            // Fresh publisher consent cannot be inferred from the bundle. If
            // refreshed metadata now requires it, skip this row safely.
            if (item.requiresConsent && !consented.contains(item.appId)) {
                ++*skipped;
                continue;
            }
            try {
                submit(current, item.appId, plan.mirrorPreference, consented.contains(item.appId), item.installedVersion);
                queued->insert(item.appId);
            } catch (...) {
                ++*failures;
            }
        }
    }, [this, queued, reserved, failures, skipped](QString failure) {
        bundleBusy_ = false;
        for (const auto& id : *reserved)
            starting_.erase(id);
        bundlePending_.insert(queued->begin(), queued->end());
        for (const auto& id : *queued)
            tasks_[id] = {TaskState::Running, 0, 0, {}};
        bundleFailed_ = *failures + (failure.isEmpty() ? 0 : 1);
        bundleSkipped_ = *skipped;
        ++taskRevision_;
        page_ = "myapps";
        build();
        if (!failure.isEmpty())
            bundleMessage(false, false);
        updateBundleProgress();
        refresh();
    });
}
void StoreWindow::updateBundleProgress() {
    if (bundlePending_.empty() && !bundleRestored_ && !bundleFailed_ && !bundleSkipped_)
        return;
    for (auto it = bundlePending_.begin(); it != bundlePending_.end();) {
        const auto task = tasks_.find(*it);
        if (task == tasks_.end() || task->second.state == TaskState::Running) {
            ++it;
            continue;
        }
        if (task->second.state == TaskState::Installed)
            ++bundleRestored_;
        else
            ++bundleFailed_;
        it = bundlePending_.erase(it);
    }
    for (const auto* name : {"export_bundle", "import_bundle"})
        for (auto* button : root_->findChildren<QPushButton*>(name))
            if (button->isVisibleTo(root_))
                button->setEnabled(catalogValid_ && !loading_ && !bundleBusy_ && !updating_ && bundlePending_.empty());
    notice_ = tr("App restore: %1 completed · %2 in progress · %3 failed · %4 skipped",
                 "应用恢复：完成 %1 个 · 进行中 %2 个 · 失败 %3 个 · 跳过 %4 个")
                  .arg(bundleRestored_).arg(bundlePending_.size()).arg(bundleFailed_).arg(bundleSkipped_);
    if (noticeLabel_) {
        noticeLabel_->setText(notice_);
        noticeLabel_->show();
    }
}
} // namespace nh::ui
