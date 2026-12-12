#include "store_window.h"
#include "adaptive_ui.h"
#include <QAbstractButton>
#include <QFrame>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <chrono>

namespace nh::ui {
namespace {
QString appName(const App& app, bool zh) {
    return QString::fromStdString(zh && !app.nameZh.empty() ? app.nameZh : app.nameEn);
}
} // namespace

bool StoreWindow::canChange(const std::string& id) const {
    return !updating_ && !bundleBusy_ && !restoring_.contains(id) && !starting_.contains(id);
}

bool StoreWindow::canUpdate(const App& app) const {
    const auto entry = installed_.find(app.appId);
    const auto task = tasks_.find(app.appId);
    return catalogValid_ && entry != installed_.end() && entry->second != app.version &&
           artifactFor(app, hostArch()) && (task == tasks_.end() || task->second.state != TaskState::Running);
}

void StoreWindow::updateBanner() {
    if (updateTotal_ && !updating_) {
        QString summary = tr("%1 updated · %2 failed · %3 skipped or cancelled",
                             "已更新 %1 个 · 失败 %2 个 · 跳过或取消 %3 个")
                              .arg(updated_)
                              .arg(failedUpdates_.size())
                              .arg(skipped_);
        if (!failedUpdates_.empty())
            summary += "\n" + tr("Could not update %1.", "更新失败：%1。").arg(failedUpdates_.join(", "));
        auto* result = text(summary, failedUpdates_.empty() ? "muted" : "error");
        result->setObjectName("update_summary");
        body_->addWidget(result);
    }
    const int count = std::count_if(catalog_.apps.begin(), catalog_.apps.end(),
                                    [this](const App& app) { return canUpdate(app); });
    if (!updating_ && count < 2)
        return;
    auto* frame = new QFrame;
    frame->setProperty("role", "card");
    auto* layout = new QVBoxLayout(frame);
    layout->setContentsMargins(22, 16, 22, 16);
    QString heading = tr("%1 updates available", "有 %1 个应用可更新").arg(count);
    if (updating_) {
        const auto app = std::find_if(catalog_.apps.begin(), catalog_.apps.end(),
                                      [this](const App& a) { return a.appId == activeUpdate_; });
        const QString name =
            app == catalog_.apps.end() ? QString::fromStdString(activeUpdate_) : appName(*app, zh_);
        heading = batchStop_.stop_requested()
                      ? tr("Stopping updates…", "正在停止更新…")
                      : tr("Updating %1 · %2 of %3", "正在更新 %1 · 第 %2 个，共 %3 个")
                            .arg(name)
                            .arg(updateTotal_ - updateQueue_.size())
                            .arg(updateTotal_);
    }
    auto* label = text(heading, "heading");
    label->setObjectName("update_banner");
    layout->addWidget(label);
    auto* action = new QPushButton(updating_ ? tr("Stop updates", "停止更新") : tr("Update All", "全部更新"));
    action->setObjectName(updating_ ? "stop_updates" : "update_all");
    action->setProperty("primary", !updating_);
    action->setEnabled(updating_ ? !batchStop_.stop_requested() : !bundleBusy_ && starting_.empty() && restoring_.empty());
    connect(action, &QPushButton::clicked, this,
            updating_ ? &StoreWindow::stopUpdates : &StoreWindow::startUpdates);
    layout->addWidget(action, 0, Qt::AlignLeft);
    body_->addWidget(frame);
}

void StoreWindow::startUpdates() {
    if (loading_ || updating_ || bundleBusy_ || !starting_.empty() || !restoring_.empty())
        return;
    for (const auto& app : catalog_.apps)
        if (canUpdate(app))
            updateQueue_.push_back(app);
    if (updateQueue_.empty())
        return;
    updating_ = true;
    updateTotal_ = static_cast<int>(updateQueue_.size());
    updated_ = skipped_ = 0;
    failedUpdates_.clear();
    batchStop_ = std::stop_source{};
    batchRegion_ = region_;
    nextUpdate();
}

void StoreWindow::stopUpdates() {
    if (!updating_)
        return;
    batchStop_.request_stop();
    if (auto* box = qobject_cast<QMessageBox*>(consentBox_.data()))
        box->reject();
    render();
}

void StoreWindow::nextUpdate() {
    if (batchStop_.stop_requested() || updateQueue_.empty() || !catalogValid_) {
        skipped_ += static_cast<int>(updateQueue_.size());
        updateQueue_.clear();
        updating_ = false;
        activeUpdate_.clear();
        if (page_ == "detail") {
            const auto app = std::find_if(catalog_.apps.begin(), catalog_.apps.end(), [this](const App& a) {
                return QString::fromStdString(a.appId) == detailId_;
            });
            if (app != catalog_.apps.end())
                detail(*app);
        } else {
            render();
        }
        refresh();
        return;
    }
    const App app = std::move(updateQueue_.front());
    updateQueue_.pop_front();
    activeUpdate_ = app.appId;
    render();
    requestConsent(app, [this, app](bool accepted) {
        consentBox_.clear();
        if (!accepted || batchStop_.stop_requested()) {
            ++skipped_;
            QTimer::singleShot(0, this, &StoreWindow::nextUpdate);
            return;
        }
        auto installed = api_.installed;
        auto install = api_.install;
        auto tasks = api_.tasks;
        auto cancel = api_.cancel;
        auto state = std::make_shared<TaskState>(TaskState::Paused);
        // install() only submits a job. Wait off the GUI thread for that specific job's
        // terminal state before advancing. The store keeps terminal jobs until a retry.
        run(
            [app, region = batchRegion_, stop = batchStop_.get_token(), alive = alive_, installed, install,
             tasks, cancel, state] {
                const auto apps = installed();
                const auto entry = apps.find(app.appId);
                if (stop.stop_requested() || entry == apps.end() || entry->second == app.version) {
                    *state = TaskState::Cancelled;
                    return;
                }
                install(app, region);
                bool cancelSent = false;
                for (;;) {
                    if (stop.stop_requested() && !cancelSent) {
                        cancel(app.appId);
                        cancelSent = true;
                    }
                    if (!alive->load()) {
                        if (!cancelSent)
                            cancel(app.appId);
                        return;
                    }
                    const auto snapshot = tasks();
                    const auto job = snapshot.find(app.appId);
                    if (job == snapshot.end())
                        throw std::runtime_error("Update job is no longer available");
                    *state = job->second.state;
                    if (*state != TaskState::Running)
                        return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(75));
                }
            },
            [this, app, state](QString failure) {
                if (!failure.isEmpty() || *state == TaskState::Paused)
                    failedUpdates_ << appName(app, zh_);
                else if (*state == TaskState::Installed)
                    ++updated_;
                else
                    ++skipped_;
                nextUpdate();
            });
    });
}

void StoreWindow::confirmRestore(const App& app) {
    const auto prev = previous_.find(app.appId);
    if (prev == previous_.end() || !canChange(app.appId) || !api_.restorePrevious)
        return;
    restoring_.insert(app.appId);
    const auto version = QString::fromStdString(prev->second);
    auto* box = new QMessageBox(QMessageBox::Question, tr("Restore previous version", "恢复上一版本"),
                                tr("Restore %1 to version %2? Your files and settings will be kept.",
                                   "将 %1 恢复到 %2 版本？你的文件和设置都会保留。")
                                    .arg(appName(app, zh_), version),
                                QMessageBox::Yes | QMessageBox::No, this);
    box->setObjectName("rollback_confirmation");
    box->setTextFormat(Qt::PlainText);
    box->button(QMessageBox::Yes)->setText(tr("Restore", "恢复"));
    box->button(QMessageBox::No)->setText(tr("Cancel", "取消"));
    box->setDefaultButton(QMessageBox::No);
    box->setEscapeButton(QMessageBox::No);
    box->setAttribute(Qt::WA_DeleteOnClose);
    connect(box, &QMessageBox::finished, this, [this, box, id = app.appId, expected = prev->second](int) {
        if (box->clickedButton() != box->button(QMessageBox::Yes)) {
            restoring_.erase(id);
            render();
            return;
        }
        render();
        run([restore = api_.restorePrevious, id, expected] { restore(id, expected); },
            [this, id, expected](QString failure) {
                restoring_.erase(id);
                if (!failure.isEmpty()) {
                    error(failure);
                } else {
                    previous_.erase(id);
                    installed_[id] = expected;
                }
                render();
                refresh();
            });
    });
    box->open();
}
} // namespace nh::ui
