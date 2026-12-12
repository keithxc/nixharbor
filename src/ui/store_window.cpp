#include "store_window.h"
#include "adaptive_ui.h"
#include "../core/catalog_query.h"
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QRegularExpression>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
namespace nh::ui {
namespace {
QString preferences() {
    auto dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    QDir().mkpath(dir);
    return dir + "/preferences.ini";
}
QPushButton* button(const QString& title, const QString& id, QLayout* layout, std::function<void()> action,
                    bool primary = false) {
    auto* b = new QPushButton(title);
    b->setObjectName(id);
    b->setProperty("primary", primary);
    b->setCursor(Qt::PointingHandCursor);
    layout->addWidget(b);
    QObject::connect(b, &QPushButton::clicked, b, std::move(action));
    return b;
}
QFrame* card(QVBoxLayout*& layout, const QString& role = "card") {
    auto* f = new QFrame;
    f->setProperty("role", role);
    layout = new QVBoxLayout(f);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(12);
    return f;
}
QString s(const std::string& x) {
    return QString::fromStdString(x);
}
QString friendly(const QString& raw, bool zh) {
    // Technical diagnostics stay available in Details; the primary message is actionable.
    auto low = raw.toLower();
    if (low.contains("supported on linux only") || low.contains("requires linux"))
        return zh ? "可以在 macOS 浏览应用。在 NixOS 上即可安装和打开。"
                  : "You can browse apps on macOS. Install and open them on NixOS.";
    static const QRegularExpression deficit(R"(\bneed ([0-9]+) more bytes\b)",
                                            QRegularExpression::CaseInsensitiveOption);
    auto match = deficit.match(raw);
    if (match.hasMatch()) {
        bool ok = false;
        auto bytes = match.captured(1).toULongLong(&ok);
        if (ok)
            return (zh ? QString("磁盘空间不足。还需释放 %1 字节后重试。")
                       : QString("Not enough disk space. Free %1 more bytes and try again."))
                .arg(QLocale(zh ? "zh_CN" : "en_US").toString(bytes));
    }
    if (low.contains("space") || low.contains("disk"))
        return zh ? "空间不足。请释放一些磁盘空间后重试。"
                  : "Storage is full. Free some space and try again.";
    if (low.contains("sign") || low.contains("digest") || low.contains("hash"))
        return zh ? "无法确认文件安全性，已停止操作。请稍后重试。"
                  : "We could not verify this file. The operation was stopped. Try again later.";
    if (low.contains("network") || low.contains("timeout") || low.contains("connect"))
        return zh ? "暂时无法连接。请检查网络后重试。"
                  : "Could not connect. Check your connection and try again.";
    return zh ? "操作未完成。请重试，或查看详细信息。"
              : "This action could not finish. Try again or view the details.";
}
QString formatBytes(std::uint64_t bytes, bool zh) {
    const QLocale locale(zh ? "zh_CN" : "en_US");
    if (bytes < 1024)
        return locale.toString(static_cast<qulonglong>(bytes)) + (zh ? " 字节" : " bytes");
    const auto unit = bytes < 1024 * 1024 ? " KiB" : bytes < 1024ULL * 1024 * 1024 ? " MiB" : " GiB";
    const double divisor = bytes < 1024 * 1024             ? 1024.
                           : bytes < 1024ULL * 1024 * 1024 ? 1024. * 1024
                                                           : 1024. * 1024 * 1024;
    return locale.toString(bytes / divisor, 'f', 2) + unit;
}
void updateTransfer(QWidget* root, const std::string& id, const Task& task, bool zh) {
    const bool preparing = !task.total || task.done >= task.total;
    if (auto* progress = root->findChild<QProgressBar*>("progress_" + s(id))) {
        progress->setRange(0, preparing ? 0 : 100);
        if (!preparing)
            progress->setValue(static_cast<int>(100.L * task.done / task.total));
        progress->setAccessibleName(zh ? (preparing ? "正在准备应用" : "正在下载")
                                       : (preparing ? "Preparing app" : "Downloading"));
    }
    if (auto* label = root->findChild<QLabel*>("bytes_" + s(id))) {
        label->setText(preparing ? (zh ? "正在准备应用" : "Preparing app")
                                 : (zh ? QString("%1 / %2") : QString("%1 of %2"))
                                       .arg(formatBytes(task.done, zh), formatBytes(task.total, zh)));
        label->setToolTip(
            (zh ? QString("已传输 %1 / %2 字节") : QString("Transferred %1 of %2 bytes"))
                .arg(QLocale(zh ? "zh_CN" : "en_US").toString(static_cast<qulonglong>(task.done)))
                .arg(QLocale(zh ? "zh_CN" : "en_US").toString(static_cast<qulonglong>(task.total))));
    }
    if (auto* label = root->findChild<QLabel*>("phase_" + s(id)))
        label->setText(preparing ? (zh ? "安装仍在进行，可以继续浏览。"
                                       : "Installation is still in progress. You can keep browsing.")
                                 : (zh ? "正在下载安装文件…" : "Downloading installation files…"));
}
} // namespace
QString StoreWindow::tr(const char* en, const char* zh) const {
    return QString::fromUtf8(zh_ ? zh : en);
}
StoreWindow::StoreWindow(Services services, QWidget* parent)
    : QMainWindow(parent), api_(std::move(services)), alive_(std::make_shared<std::atomic_bool>(true)) {
    preferencesFile_ =
        api_.preferencesFile.empty() ? preferences() : QString::fromStdString(api_.preferencesFile.string());
    QSettings prefs(preferencesFile_, QSettings::IniFormat);
    zh_ = prefs.value("language", QLocale::system().language() == QLocale::Chinese ? "zh_CN" : "en")
              .toString() == "zh_CN";
    region_ = static_cast<Region>(std::clamp(prefs.value("region", 0).toInt(), 0, 2));
    probeHistory_.completedAt = std::max<qlonglong>(0, prefs.value("mirror/completedAt", 0).toLongLong());
    const int recommendation = prefs.value("mirror/recommended", -1).toInt();
    if (recommendation == int(Region::China) || recommendation == int(Region::Global))
        probeHistory_.recommended = static_cast<Region>(recommendation);
    appearance_ = appearanceFromName(prefs.value("appearance", "auto").toString());
    resize(1120, 850);
    setMinimumSize(640, 540);
    applyTheme(this, appearance_);
    build();
    load();
    timer_ = new QTimer(this);
    timer_->setInterval(450);
    connect(timer_, &QTimer::timeout, this, [this] { refresh(); });
    timer_->start();
}
StoreWindow::~StoreWindow() {
    alive_->store(false);
    batchStop_.request_stop();
    probeWorker_.request_stop();
    for (auto& w : workers_)
        w.thread.request_stop();
    workers_.clear();
    if (probeWorker_.joinable())
        probeWorker_.join();
}
void StoreWindow::savePreference(const char* key, const QVariant& value) {
    QSettings prefs(preferencesFile_, QSettings::IniFormat);
    prefs.setValue(key, value);
    prefs.sync();
    if (prefs.status() != QSettings::NoError)
        error(tr("Could not save your preferences.", "无法保存设置。"));
}
void StoreWindow::run(std::function<void()> action, std::function<void(QString)> done) {
    std::erase_if(workers_, [](auto& w) { return w.finished->load(); });
    auto finished = std::make_shared<std::atomic_bool>(false);
    auto alive = alive_;
    workers_.push_back(
        {finished, std::jthread([this, alive, finished, action = std::move(action), done = std::move(done)] {
             QString failure;
             try {
                 action();
             } catch (const std::exception& e) {
                 failure = QString::fromUtf8(e.what());
             } catch (...) {
                 failure = "Unexpected failure";
             }
             if (alive->load())
                 QMetaObject::invokeMethod(
                     this,
                     [this, alive, done, failure] {
                         if (alive->load())
                             done(failure);
                     },
                     Qt::QueuedConnection);
             finished->store(true);
         })});
}
void StoreWindow::error(const QString& message) {
    notice_ = friendly(message, zh_);
    if (noticeLabel_) {
        noticeLabel_->setText(notice_);
        noticeLabel_->setToolTip(message);
        noticeLabel_->show();
    }
    auto* box = new QMessageBox(QMessageBox::Warning, tr("Please try again", "请重试"), notice_,
                                QMessageBox::Ok, this);
    box->setDetailedText(message);
    localizeMessageBox(box, zh_);
    box->setAttribute(Qt::WA_DeleteOnClose);
    connect(box, &QMessageBox::finished, this, [this] {
        notice_.clear();
        if (noticeLabel_)
            noticeLabel_->hide();
    });
    box->open();
}
void StoreWindow::load() {
    if (loading_ || updating_)
        return;
    loading_ = true;
    catalogError_.clear();
    render();
    auto result = std::make_shared<Catalog>();
    auto fn = api_.catalog;
    run([fn, result] { *result = fn(); },
        [this, result](QString failure) {
            loading_ = false;
            catalogValid_ = failure.isEmpty();
            catalogError_ = failure;
            if (catalogValid_)
                catalog_ = *result;
            render();
            refresh();
        });
}
void StoreWindow::refresh() {
    if (polling_)
        return;
    polling_ = true;
    auto installed = std::make_shared<std::map<std::string, std::string>>();
    auto tasks = std::make_shared<std::map<std::string, Task>>();
    auto previous = std::make_shared<std::map<std::string, std::string>>();
    auto history = api_.previousVersions;
    auto a = api_.installed;
    auto b = api_.tasks;
    run(
        [a, b, history, installed, tasks, previous] {
            *installed = a();
            *tasks = b();
            if (history)
                *previous = history();
        },
        [this, installed, tasks, previous, revision = taskRevision_](QString failure) {
            polling_ = false;
            if (revision != taskRevision_) {
                refresh();
                return;
            }
            if (!failure.isEmpty()) {
                if (notice_.isEmpty()) {
                    notice_ = friendly(failure, zh_);
                    if (noticeLabel_) {
                        noticeLabel_->setText(notice_);
                        noticeLabel_->setToolTip(failure);
                        noticeLabel_->show();
                    }
                }
                return;
            }
            bool changed = previous_ != *previous || installed_ != *installed || tasks_.size() != tasks->size();
            if (!changed)
                for (const auto& [id, t] : *tasks) {
                    auto i = tasks_.find(id);
                    if (i == tasks_.end() || i->second.state != t.state || i->second.error != t.error) {
                        changed = true;
                        break;
                    }
                }
            const bool storageChanged = previous_ != *previous || installed_ != *installed;
            previous_ = *previous;
            installed_ = *installed;
            tasks_ = *tasks;
            updateBundleProgress();
            if (storageChanged && storage_)
                refreshStorage();
            if (changed && (page_ == "discover" || page_ == "myapps"))
                render();
            else
                for (const auto& [id, t] : tasks_) {
                    updateTransfer(this, id, t, zh_);
                }
        });
}
void StoreWindow::build() {
    auto* old = takeCentralWidget();
    if (old)
        old->deleteLater();
    root_ = new QWidget;
    setCentralWidget(root_);
    auto* outer = new QVBoxLayout(root_);
    outer->setContentsMargins(28, 20, 28, 20);
    outer->setSpacing(18);
    auto* nav = new QHBoxLayout;
    nav->addWidget(text(tr("NixHarbor", "栖港"), "heading"));
    nav->addStretch();
    for (auto id : {"discover", "myapps", "settings"}) {
        QString title = QString(id) == "discover" ? tr("Discover", "探索")
                        : QString(id) == "myapps" ? tr("My Apps", "我的应用")
                                                  : tr("Settings", "设置");
        auto* b = button(title, id, nav, [this, id] {
            page_ = id;
            build();
        });
        b->setCheckable(true);
        b->setChecked(page_ == id);
    }
    outer->addLayout(nav);
    search_ = new QLineEdit(filters().query);
    search_->setObjectName("search");
    search_->setClearButtonEnabled(true);
    search_->setPlaceholderText(tr("Search apps", "搜索应用"));
    search_->setAccessibleName(tr("Search apps", "搜索应用"));
    outer->addWidget(search_);
    search_->setVisible(page_ == "discover" || page_ == "myapps");
    search_->installEventFilter(this);
    connect(search_, &QLineEdit::textChanged, this, [this](const QString& value) {
        filters().query = value;
        render();
    });
    noticeLabel_ = text(notice_, "error");
    noticeLabel_->setObjectName("notice");
    noticeLabel_->setVisible(!notice_.isEmpty());
    outer->addWidget(noticeLabel_);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget;
    body_ = new QVBoxLayout(content);
    body_->setSizeConstraint(QLayout::SetMinAndMaxSize);
    body_->setContentsMargins(0, 0, 10, 0);
    body_->setSpacing(18);
    scroll->setWidget(content);
    outer->addWidget(scroll, 1);
    render();
    setWindowTitle(tr("NixHarbor", "栖港 · NixHarbor"));
}
void StoreWindow::render() {
    if (!body_ || page_ == "detail")
        return;
    const auto focusName = QApplication::focusWidget() ? QApplication::focusWidget()->objectName() : QString();
    while (auto* i = body_->takeAt(0)) {
        if (i->widget()) {
            i->widget()->hide();
            i->widget()->deleteLater();
        }
        delete i;
    }
    if (page_ == "settings") {
        settings();
        restoreFocus(focusName);
        return;
    }
    const bool mine = page_ == "myapps";
    auto* title = text(mine ? tr("My Apps", "我的应用") : tr("Discover apps", "探索应用"), "title");
    title->setObjectName("page_title");
    body_->addWidget(title);
    if (mine)
        updateBanner();
    if (loading_)
        body_->addWidget(text(tr("Checking the app collection…", "正在检查应用目录…"), "muted"));
    if (!catalogError_.isEmpty()) {
        body_->addWidget(
            text(tr("The app collection could not be verified. Your installed apps are still here.",
                    "暂时无法验证应用目录，已安装的应用仍可使用。"),
                 "error"));
        button(tr("Check again", "重新检查"), "retry_catalog", body_, [this] { load(); });
    }
    auto* panel = new AdaptivePanel;
    body_->addWidget(panel);
    std::vector<App> apps = catalogValid_ ? catalog_.apps : std::vector<App>{};
    if (mine)
        for (const auto& [id, v] : installed_)
            if (std::none_of(apps.begin(), apps.end(), [&](auto& a) { return a.appId == id; })) {
                App a;
                a.appId = id;
                a.nameEn = id;
                a.nameZh = id;
                a.version = v;
                apps.push_back(a);
            }
    if (mine)
        std::erase_if(apps, [this](const App& app) {
            return !installed_.contains(app.appId) && !tasks_.contains(app.appId);
        });
    Catalog available(catalog_.version, std::move(apps));
    filterControls(available);
    if (mine)
        bundleControls();
    // Filters precede results in the visual and keyboard order.
    body_->removeWidget(panel);
    body_->addWidget(panel);
    int count = 0;
    for (const auto* selected : queryCatalog(available, filters().query.toStdString(), filters().category.toStdString())) {
        const auto& app = *selected;
        ++count;
        QVBoxLayout* l;
        auto* frame = card(l);
        frame->setObjectName("app_" + s(app.appId));
        auto* header = new QHBoxLayout;
        auto* icon = new QLabel;
        icon->setPixmap(appIcon(s(app.appId)).pixmap(64, 64));
        header->addWidget(icon);
        auto* names = new QVBoxLayout;
        names->addWidget(text(s(zh_ && !app.nameZh.empty() ? app.nameZh : app.nameEn), "heading"));
        const auto entry = installed_.find(app.appId);
        const bool has = entry != installed_.end();
        const auto& shownVersion = mine && has ? entry->second : app.version;
        names->addWidget(text(s(app.publisher) + "  ·  " + s(shownVersion), "muted"));
        header->addLayout(names, 1);
        l->addLayout(header);
        const auto summary = appSummary(app, zh_);
        if (!summary.empty())
            l->addWidget(text(s(summary), "muted"));
        auto t = tasks_.find(app.appId);
        bool running = t != tasks_.end() && t->second.state == TaskState::Running;
        const bool update = has && entry->second != app.version;
        if (update)
            l->addWidget(text(
                mine ? tr("Version %1 available", "可更新至 %1").arg(s(app.version))
                     : tr("Installed: %1 · Update available", "已安装 %1 · 可更新").arg(s(entry->second)),
                "muted"));
        if (t != tasks_.end()) {
            if (running) {
                auto* progress = new QProgressBar;
                progress->setObjectName("progress_" + s(app.appId));
                progress->setTextVisible(false);
                l->addWidget(progress);
                auto* bytes = text({}, "muted");
                bytes->setObjectName("bytes_" + s(app.appId));
                l->addWidget(bytes);
                auto* phase = text({}, "muted");
                phase->setObjectName("phase_" + s(app.appId));
                l->addWidget(phase);
                updateTransfer(frame, app.appId, t->second, zh_);
            } else if (t->second.state != TaskState::Installed) {
                auto* status =
                    text(t->second.error.empty() ? tr("Paused. Ready when you are.", "已暂停，随时可以继续。")
                                                 : friendly(s(t->second.error), zh_),
                         "error");
                status->setToolTip(s(t->second.error));
                l->addWidget(status);
            }
        } else if (has)
            l->addWidget(text(tr("Ready to open", "已安装，随时打开"), "muted"));
        else if (app.requiresConsent)
            l->addWidget(text(tr("Publisher terms apply", "安装前需同意发布者条款"), "muted"));
        else if (!app.license.empty())
            l->addWidget(text(s(app.license), "muted"));
        auto* actions = new FlowLayout;
        l->addLayout(actions);
        if (running)
            button(tr("Cancel", "取消"), "cancel_" + s(app.appId), actions, [this, id = app.appId] {
                auto fn = api_.cancel;
                run([fn, id] { fn(id); },
                    [this](QString e) {
                        if (!e.isEmpty())
                            error(e);
                        refresh();
                    });
            });
        else if (has)
            button(
                tr("Open", "打开"), "open_" + s(app.appId), actions,
                [this, id = app.appId] {
                    auto fn = api_.open;
                    run([fn, id] { fn(id); },
                        [this](QString e) {
                            if (!e.isEmpty())
                                error(e);
                        });
                },
                true);
        if (!running && (!has || update)) {
            bool retry = t != tasks_.end() && t->second.state != TaskState::Installed;
            auto* b = button(
                retry    ? tr("Retry", "重试")
                : update ? tr("Update", "更新")
                         : tr("Install", "安装"),
                "install_" + s(app.appId), actions, [this, app] { install(app); }, !has);
            const bool available = catalogValid_ && artifactFor(app, hostArch());
            b->setEnabled(available && canChange(app.appId));
            if (!available) {
                b->setToolTip(tr("Not available for this computer yet", "暂未适配这台电脑"));
                l->addWidget(text(tr("Not available for this computer yet", "暂未适配这台电脑"), "muted"));
            }
        }
        button(tr("Details", "详情"), "details_" + s(app.appId), actions, [this, app] { detail(app); });
        if (mine && has && !running) {
            if (previous_.contains(app.appId) && api_.restorePrevious)
                button(tr("Restore previous version", "恢复上一版本"), "restore_" + s(app.appId), l,
                       [this, app] { confirmRestore(app); })
                    ->setEnabled(canChange(app.appId));
            button(tr("Uninstall", "卸载"), "remove_" + s(app.appId), l,
                   [this, id = app.appId] { remove(id); })
                ->setEnabled(canChange(app.appId));
            auto* note = text(tr("Keeps personal files.", "保留个人文件。"), "muted");
            note->setObjectName("uninstall_note_" + s(app.appId));
            l->addWidget(note);
        }
        panel->add(frame);
    }
    if (count == 0) {
        body_->removeWidget(panel);
        panel->hide();
        panel->deleteLater();
        QVBoxLayout* empty;
        auto* frame = card(empty);
        frame->setObjectName("empty_results");
        empty->addWidget(text(
            mine && filters().query.isEmpty() && filters().category.isEmpty()
                ? tr("Your apps will feel at home here.", "安装后，应用会在这里等你。")
                : tr("No matches. Try another name or category.", "没有找到，换个名称或分类试试。"),
            "heading"));
        if (!filters().query.isEmpty() || !filters().category.isEmpty())
            button(tr("Reset Filters", "重置筛选"), "reset_filters", empty, [this] { resetFilters(); });
        if (mine)
            button(tr("Discover apps", "探索应用"), "explore", empty, [this] {
                page_ = "discover";
                build();
            });
        body_->addWidget(frame);
    }
    body_->addStretch();
    restoreFocus(focusName);
}

} // namespace nh::ui
