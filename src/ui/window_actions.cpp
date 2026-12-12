#include "store_window.h"
#include "adaptive_ui.h"
#include <QAbstractButton>
#include <QComboBox>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QDir>
#include <QDesktopServices>
#include <QUrl>
#include <QPointer>
#include <QVBoxLayout>
#include <algorithm>
namespace nh::ui {
namespace {
template <class T> T* visibleChild(QWidget* root, const char* name) {
    for (auto* child : root->findChildren<T*>(name))
        if (child->isVisibleTo(root))
            return child;
    return nullptr;
}
QPushButton* action(const QString& label, const QString& name, QVBoxLayout* l, QObject* owner,
                    std::function<void()> fn) {
    auto* b = new QPushButton(label);
    b->setObjectName(name);
    l->addWidget(b);
    QObject::connect(b, &QPushButton::clicked, owner, std::move(fn));
    return b;
}
QString s(const std::string& value) {
    return QString::fromStdString(value);
}
QString cleanupName(const std::string& id) {
    // Store's cleanPersonal allowlist; these are config/cache names, not chat-file locations.
    static const std::map<std::string, std::string> names{
        {"vlc", "vlc"},   {"wechat", "WeChat"},     {"qq", "QQ"},
        {"gimp", "GIMP"}, {"inkscape", "inkscape"}, {"alacritty", "alacritty"}};
    const auto entry = names.find(id);
    return entry == names.end() ? QString() : s(entry->second);
}
} // namespace
void StoreWindow::settings() {
    body_->addWidget(text(tr("Settings", "设置"), "title"));
    body_->addWidget(text(tr("Appearance", "外观"), "heading"));
    auto* appearance = new QComboBox;
    appearance->setObjectName("appearance");
    appearance->setAccessibleName(tr("Appearance", "外观"));
    appearance->addItems(
        {tr("Automatic · Follow system", "自动 · 跟随系统"), tr("Light", "浅色"), tr("Dark", "深色")});
    appearance->setCurrentIndex(static_cast<int>(appearance_));
    body_->addWidget(appearance);
    connect(appearance, &QComboBox::currentIndexChanged, this, [this](int index) {
        appearance_ = static_cast<Appearance>(index);
        savePreference("appearance", appearanceName(appearance_));
        applyTheme(this, appearance_);
    });
    body_->addWidget(text(
        tr("Automatic updates when your system appearance changes.", "自动模式会随系统外观变化。"), "muted"));
    body_->addWidget(text(tr("Interface language", "界面语言"), "heading"));
    auto* lang = new QComboBox;
    lang->setObjectName("language");
    lang->addItem("English", "en");
    lang->addItem("简体中文", "zh_CN");
    lang->setCurrentIndex(zh_ ? 1 : 0);
    lang->setAccessibleName(tr("Interface language", "界面语言"));
    body_->addWidget(lang);
    connect(lang, &QComboBox::currentIndexChanged, this, [this](int n) {
        zh_ = n == 1;
        savePreference("language", zh_ ? "zh_CN" : "en");
        build();
    });
    body_->addWidget(text(tr("Download location", "下载地区"), "heading"));
    auto* region = new QComboBox;
    region->setObjectName("region");
    region->addItems({tr("Automatic", "自动选择"), tr("Mainland China", "中国大陆"), tr("Global", "全球")});
    region->setCurrentIndex(static_cast<int>(region_));
    region->setAccessibleName(tr("Download location", "下载地区"));
    body_->addWidget(region);
    connect(region, &QComboBox::currentIndexChanged, this, [this](int n) {
        region_ = static_cast<Region>(n);
        savePreference("region", n);
        updateMirrorSummary();
    });
    body_->addWidget(text(tr("Automatic checks available sources. Your choice applies to the next download.",
                             "自动模式会检查可用来源。更改地区后，从下一次下载生效。"),
                          "muted"));
    body_->addWidget(text(tr("Connection check app", "连接检测应用"), "heading"));
    auto* apps = new QComboBox;
    apps->setObjectName("probe_app");
    apps->setAccessibleName(tr("Connection check app", "连接检测应用"));
    for (const auto& app : catalog_.apps)
        if (artifactFor(app, hostArch()))
            apps->addItem(s(zh_ && !app.nameZh.empty() ? app.nameZh : app.nameEn) + " (" + s(app.appId) + ")",
                          s(app.appId));
    int selected = apps->findData(probeAppId_);
    if (selected < 0 && apps->count())
        selected = 0;
    apps->setCurrentIndex(selected);
    probeAppId_ = apps->currentData().toString();
    body_->addWidget(apps);
    connect(apps, &QComboBox::currentIndexChanged, this, [this, apps] {
        probeAppId_ = apps->currentData().toString();
        render();
    });
    const auto chosen = std::find_if(catalog_.apps.begin(), catalog_.apps.end(),
                                     [this](const App& app) { return s(app.appId) == probeAppId_; });
    if (chosen != catalog_.apps.end())
        probeControls(*chosen);
    else
        body_->addWidget(text(tr("No apps available to check. Reload the collection.",
                                 "暂无可检测的应用，请重新检查应用目录。"),
                              "muted"));
    auto status = loading_ ? tr("Checking…", "正在检查…")
                  : catalogValid_
                      ? tr("Verified collection · edition %1 · %2 apps", "已验证目录 · 第 %1 版 · %2 款应用")
                            .arg(catalog_.version)
                            .arg(catalog_.apps.size())
                      : tr("Collection unavailable. Check again before installing.",
                           "目录暂不可用，安装前请重新检查。");
    auto* label = text(status, "muted");
    label->setObjectName("catalog_status");
    label->setToolTip(catalogError_);
    body_->addWidget(label);
    action(tr("Check collection again", "重新检查应用目录"), "reload_catalog", body_, this,
           [this] { load(); })->setEnabled(!updating_);
    auto* summary = text(mirrorSummary(), "muted");
    summary->setObjectName("mirror_summary");
    body_->addWidget(summary);
    body_->addWidget(text(tr("Save a portable diagnostics report to a local JSON file you choose.",
                             "将便携诊断报告保存到您选择的本地 JSON 文件。"), "muted"));
    action(tr("Export diagnostics", "导出诊断信息"), "export_diagnostics", body_, this,
           [this] { exportDiagnostics(); })->setEnabled(bool(api_.diagnostics) && !diagnosticsSaving_);
    body_->addStretch();
}
void StoreWindow::detail(const App& app) {
    detailId_ = s(app.appId);
    page_ = "detail";
    build();
    action(tr("Back to apps", "返回应用列表"), "back", body_, this, [this] {
        page_ = "discover";
        build();
    });
    auto* icon = new QLabel;
    icon->setPixmap(appIcon(s(app.appId), 100).pixmap(100, 100));
    body_->addWidget(icon);
    body_->addWidget(text(s(zh_ && !app.nameZh.empty() ? app.nameZh : app.nameEn), "title"));
    body_->addWidget(text(s(app.publisher) + " · " + s(app.version), "heading"));
    body_->addWidget(text(tr("License: ", "许可：") + s(app.license), "muted"));
    body_->addWidget(text(tr("Last checked: ", "最近验证：") + s(app.lastVerifiedDate), "muted"));
    body_->addWidget(text(s(app.redistribution), "muted"));
    if (installed_.contains(app.appId)) {
        action(tr("Open", "打开"), "detail_open", body_, this, [this, id = app.appId] {
            auto fn = api_.open;
            run([fn, id] { fn(id); },
                [this](QString e) {
                    if (!e.isEmpty())
                        error(e);
                });
        });
        action(tr("Uninstall", "卸载"), "detail_remove", body_, this, [this, id = app.appId] { remove(id); })
            ->setEnabled(canChange(app.appId));
        body_->addWidget(text(tr("Uninstall keeps personal files.", "卸载保留个人文件。"), "muted"));
        if (!cleanupName(app.appId).isEmpty())
            action(tr("Uninstall and clear settings/cache…", "卸载并清理设置/缓存…"), "detail_clear", body_,
                   this, [this, id = app.appId] { remove(id, true); })
                ->setEnabled(canChange(app.appId));
    } else {
        auto* b = action(tr("Install", "安装"), "detail_install", body_, this, [this, app] { install(app); });
        auto it = tasks_.find(app.appId);
        b->setEnabled(canChange(app.appId) && catalogValid_ && artifactFor(app, hostArch()) &&
                      (it == tasks_.end() || it->second.state != TaskState::Running));
    }
    probeControls(app);
    body_->addStretch();
}
void StoreWindow::probeControls(const App& app) {
    body_->addWidget(text(tr("Check source reachability, latency and download speed for this app using the "
                             "selected download location.",
                             "使用所选下载地区，检测此应用来源的连通性、延迟和下载速度。"),
                          "muted"));
    auto* result = text(tr("No checks yet.", "尚未检测。"), "muted");
    result->setObjectName("probe_results");
    body_->addWidget(result);
    auto* start =
        action(tr("Check connection", "检测连接"), "probe", body_, this, [this, app] { probe(app); });
    start->setProperty("probeAvailable", artifactFor(app, hostArch()) != nullptr);
    start->setEnabled(!probing_ && start->property("probeAvailable").toBool());
    auto* stop = action(tr("Stop checking", "停止检测"), "stop_probe", body_, this, [this] {
        probeWorker_.request_stop();
        if (auto* l = visibleChild<QLabel>(root_, "probe_results"))
            l->setText(tr("Stopping…", "正在停止…"));
    });
    stop->setEnabled(probing_);
}
void StoreWindow::probe(const App& app) {
    if (probing_)
        return;
    if (probeWorker_.joinable())
        probeWorker_.join();
    const auto* artifact = artifactFor(app, hostArch());
    if (!artifact)
        return;
    QPointer<QLabel> label = visibleChild<QLabel>(root_, "probe_results");
    const auto region = region_;
    const auto location = region == Region::China    ? tr("Mainland China", "中国大陆")
                          : region == Region::Global ? tr("Global", "全球")
                                                     : tr("Automatic", "自动选择");
    const auto context =
        tr("App: %1 · Region: %2", "应用：%1 · 地区：%2")
            .arg(s(zh_ && !app.nameZh.empty() ? app.nameZh : app.nameEn) + " (" + s(app.appId) + ")",
                 location);
    if (label)
        label->setText(context + "\n" + tr("Checking your connection…", "正在检测连接…"));
    if (auto* b = visibleChild<QPushButton>(root_, "probe"))
        b->setEnabled(false);
    if (auto* b = visibleChild<QPushButton>(root_, "stop_probe"))
        b->setEnabled(true);
    probing_ = true;
    auto fn = api_.probe;
    auto alive = alive_;
    probeWorker_ =
        std::jthread([this, fn, alive, region, label, context, id = app.appId, a = *artifact](std::stop_token stop) {
            std::vector<Probe> results;
            QString failure;
            try {
                results = fn(a, region, stop);
            } catch (const std::exception& e) {
                failure = QString::fromUtf8(e.what());
            } catch (...) {
                failure = "Connection check failed";
            }
            if (alive->load())
                QMetaObject::invokeMethod(
                    this,
                    [this, alive, label, context, id, region, results, failure, cancelled = stop.stop_requested()] {
                        if (!alive->load())
                            return;
                        probing_ = false;
                        if (auto* b = visibleChild<QPushButton>(root_, "probe"))
                            b->setEnabled(b->property("probeAvailable").toBool());
                        if (auto* b = visibleChild<QPushButton>(root_, "stop_probe"))
                            b->setEnabled(false);
                        if (!cancelled && failure.isEmpty()) {
                            latestCheck_ = MirrorCheck{id, region, results};
                            updateMirrorSummary();
                        }
                        // A result belongs only to the view that started it, even after
                        // navigating/rebuilding.
                        if (!label)
                            return;
                        if (cancelled) {
                            label->setText(context + "\n" + tr("Check stopped.", "检测已停止。"));
                            return;
                        }
                        if (!failure.isEmpty()) {
                            label->setText(context + "\n" +
                                           tr("Could not check sources. Please try again.",
                                              "暂时无法检测来源，请重试。"));
                            label->setToolTip(failure);
                            return;
                        }
                        QStringList lines{context};
                        for (const auto& p : results)
                            lines << s(p.url) + "  ·  " +
                                         (p.reachable ? tr("Available · %1 ms · %2 MB/s",
                                                           "可连接 · %1 毫秒 · %2 MB/秒")
                                                            .arg(p.milliseconds)
                                                            .arg(p.bytesPerSecond / 1000000., 0, 'f', 1)
                                                      : tr("Unavailable", "暂不可用"));
                        if (results.empty())
                            lines << tr("No sources available for this location.", "此地区暂无可用来源。");
                        label->setText(lines.join("\n"));
                    },
                    Qt::QueuedConnection);
        });
}
void StoreWindow::install(const App& app) {
    if (!canChange(app.appId))
        return;
    starting_.insert(app.appId);
    requestConsent(app, [this, app](bool accepted) {
        if (!accepted) {
            starting_.erase(app.appId);
            render();
            return;
        }
        auto fn = api_.install;
        auto region = region_;
        // starting_ disables repeat clicks. Cancellation becomes available after submission.
        if (page_ == "detail") {
            page_ = "myapps";
            build();
        } else
            render();
        run([fn, app, region] { fn(app, region); },
            [this, id = app.appId](QString e) {
                starting_.erase(id);
                ++taskRevision_; // Discard a poll that began before this job was registered.
                tasks_[id] = e.isEmpty() ? Task{TaskState::Running, 0, 0, {}}
                                         : Task{TaskState::Paused, 0, 0, e.toStdString()};
                render();
                if (!e.isEmpty())
                    error(e);
                refresh();
            });
    });
}
void StoreWindow::requestConsent(const App& app, std::function<void(bool)> done) {
    if (!app.requiresConsent) {
        done(true);
        return;
    }
    auto* box = new QMessageBox(QMessageBox::Question, tr("Publisher terms", "发布者条款"),
                                tr("Please review the publisher's license before installing.\n\n",
                                   "安装前，请确认已阅读并同意发布者许可。\n\n") +
                                    s(app.license) + "\n" + s(app.redistribution),
                                QMessageBox::NoButton, this);
    box->setTextFormat(Qt::PlainText);
    QUrl terms;
    if (app.appId == "wechat")
        terms = QUrl("https://weixin.qq.com/cgi-bin/readtemplate?lang=zh_CN&t=weixin_agreement&s=default");
    if (app.appId == "qq")
        terms = QUrl("https://zc.qq.com/chs/agreement1_chs.html");
    if (!terms.isEmpty()) {
        const auto linkText = tr("Read publisher terms", "阅读发布者条款");
        box->setTextFormat(Qt::RichText);
        box->setTextInteractionFlags(Qt::TextBrowserInteraction);
        box->setText(
            box->text().toHtmlEscaped().replace("\n", "<br>") +
            QStringLiteral("<br><br><a href=\"%1\">%2</a>").arg(terms.toString().toHtmlEscaped(), linkText));
    }
    auto* accept = box->addButton(tr("Agree and install", "同意并安装"), QMessageBox::AcceptRole);
    box->addButton(tr("Cancel", "取消"), QMessageBox::RejectRole);
    box->setAttribute(Qt::WA_DeleteOnClose);
    if (updating_)
        consentBox_ = box;
    connect(box, &QMessageBox::finished, this, [box, accept, done](int) {
        done(box->clickedButton() == accept);
    });
    box->open();
    if (!terms.isEmpty()) {
        // Polishing the native message box applies the platform's default link flags.
        for (auto* label : box->findChildren<QLabel*>()) {
            if (label->text() != box->text())
                continue;
            label->setTextInteractionFlags(Qt::TextBrowserInteraction);
            label->setOpenExternalLinks(false);
            connect(label, &QLabel::linkActivated, box, [terms] { QDesktopServices::openUrl(terms); });
        }
    }
}
void StoreWindow::remove(const std::string& id, bool clearSettings) {
    if (!canChange(id))
        return;
    if (clearSettings) {
        const auto name = cleanupName(id);
        if (name.isEmpty())
            return;
        const auto home = qEnvironmentVariable("HOME");
        QStringList paths;
        for (const auto* key : {"XDG_CONFIG_HOME", "XDG_CACHE_HOME"}) {
            auto base = qEnvironmentVariable(key);
            if (base.isEmpty())
                base = home + (QString(key) == "XDG_CONFIG_HOME" ? "/.config" : "/.cache");
            // Resolve the same base boundary as Store, including symlinked XDG roots.
            std::error_code ec;
            auto resolved = std::filesystem::weakly_canonical(
                std::filesystem::path(base.toStdString()).lexically_normal(), ec);
            paths << QDir(ec ? base : s(resolved.string())).filePath(name);
        }
        auto* box = new QMessageBox(QMessageBox::Warning, tr("Clear settings and cache?", "清理设置和缓存？"),
                                    tr("Uninstall %1 and permanently delete these settings/cache directories "
                                       "and their contents?\n\n%2",
                                       "卸载 %1，并永久删除以下设置/缓存目录及其内容？\n\n%2")
                                        .arg(s(id), paths.join("\n")),
                                    QMessageBox::Yes | QMessageBox::No, this);
        box->setObjectName("clear_settings_confirmation");
        box->setDefaultButton(QMessageBox::No);
        box->setEscapeButton(QMessageBox::No);
        localizeMessageBox(box, zh_);
        box->setAttribute(Qt::WA_DeleteOnClose);
        connect(box, &QMessageBox::finished, this, [this, box, id](int) {
            if (box->clickedButton() != box->button(QMessageBox::Yes))
                return;
            auto fn = api_.uninstall;
            run([fn, id] { fn(id, true); },
                [this](QString e) {
                    if (!e.isEmpty())
                        error(e);
                    page_ = "myapps";
                    build();
                    refresh();
                });
        });
        box->open();
        return;
    }
    if (auto* b = findChild<QPushButton*>("remove_" + s(id)))
        b->setEnabled(false);
    if (auto* b = findChild<QPushButton*>("detail_remove"))
        b->setEnabled(false);
    auto fn = api_.uninstall;
    run([fn, id] { fn(id, false); },
        [this](QString e) {
            if (!e.isEmpty())
                error(e);
            page_ = "myapps";
            build();
            refresh();
        });
}
} // namespace nh::ui
