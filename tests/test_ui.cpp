#include "ui/store_window.h"
#include "ui/adaptive_ui.h"
#include <QApplication>
#include <QAbstractButton>
#include <QComboBox>
#include <QDialog>
#include <QMessageBox>
#include <QDir>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QProgressBar>
#include <QFontMetricsF>
#include <QSettings>
#include <QScrollArea>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QTextEdit>
#include <QTextDocument>
#include <QTextBlock>
#include <QTextFragment>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include "ui_appearance_audit.h"
#include <filesystem>
#include <iostream>
#include <mutex>
#include <stdexcept>
using namespace nh;
using namespace nh::ui;
namespace {
void require(bool ok, const std::string& why) {
    if (!ok)
        throw std::runtime_error(why);
}
void settle(int ms = 80) {
    QElapsedTimer t;
    t.start();
    do {
        QApplication::processEvents();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::msleep(2);
    } while (t.elapsed() < ms);
}
template <class F> void until(F condition, const char* message) {
    QElapsedTimer t;
    t.start();
    while (!condition() && t.elapsed() < 4000)
        settle(10);
    require(condition(), message);
}
QPushButton* visibleButton(QWidget& w, const char* name) {
    for (auto* b : w.findChildren<QPushButton*>(name))
        if (b->isVisibleTo(&w))
            return b;
    return nullptr;
}
QPushButton* button(QWidget& w, const char* name) {
    const auto why = std::string("Missing visible action: ") + name;
    until([&] { return visibleButton(w, name) != nullptr; }, why.c_str());
    return visibleButton(w, name);
}
void click(QWidget& w, const char* name) {
    const auto why = std::string("Action unavailable: ") + name;
    until([&] {
        const auto* b = visibleButton(w, name);
        return b && b->isEnabled();
    }, why.c_str());
    visibleButton(w, name)->click();
    settle();
}
template <class T> T* currentWidget(StoreWindow& window, const char* name) {
    auto* root = window.centralWidget();
    if (!root || !root->isVisibleTo(&window))
        return nullptr;
    for (auto* child : root->findChildren<T*>(name))
        if (child->isVisibleTo(root))
            return child;
    return nullptr;
}
void publisherAgreement(QMessageBox& box, const QUrl& expected) {
    int links = 0;
    for (auto* label : box.findChildren<QLabel*>()) {
        QTextDocument document;
        document.setHtml(label->text());
        for (auto block = document.begin(); block.isValid(); block = block.next())
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const auto format = it.fragment().charFormat();
                if (!format.isAnchor() || format.anchorHref().isEmpty())
                    continue;
                ++links;
                const QUrl actual(format.anchorHref(), QUrl::StrictMode);
                require(actual.isValid() && actual == expected &&
                            QUrlQuery(actual).queryItems(QUrl::FullyDecoded) ==
                                QUrlQuery(expected).queryItems(QUrl::FullyDecoded),
                        "Publisher agreement URL or decoded query differs");
                require(label->textInteractionFlags().testFlag(Qt::LinksAccessibleByKeyboard) &&
                            label->textInteractionFlags().testFlag(Qt::LinksAccessibleByMouse),
                        "Publisher agreement is not interactive");
            }
    }
    require(links == 1, "Expected one publisher agreement link");
}
struct Model {
    std::mutex mutex;
    Catalog catalog;
    std::map<std::string, std::string> installed;
    std::map<std::string, Task> tasks;
    int installs{}, opens{}, removes{}, probes{};
    bool clean{}, failCatalog{}, failOpen{};
    std::string installError, removedId;
    Artifact probedArtifact;
    Region chosen{Region::Auto}, probeRegion{Region::Auto};
};
Services services(const std::shared_ptr<Model>& m) {
    return {[m] {
                std::lock_guard l(m->mutex);
                if (m->failCatalog)
                    throw std::runtime_error("signature rejected");
                return m->catalog;
            },
            [m] {
                std::lock_guard l(m->mutex);
                return m->installed;
            },
            [m] {
                std::lock_guard l(m->mutex);
                return m->tasks;
            },
            [m](const App& a, Region r) {
                std::lock_guard l(m->mutex);
                ++m->installs;
                m->chosen = r;
                if (!m->installError.empty())
                    throw std::runtime_error(m->installError);
                auto size = a.artifacts.front().size;
                m->tasks[a.appId] = {TaskState::Running, size / 4, size, {}};
            },
            [m](const std::string& id) {
                std::lock_guard l(m->mutex);
                m->tasks[id].state = TaskState::Cancelled;
            },
            [m](const std::string&) {
                std::lock_guard l(m->mutex);
                if (m->failOpen)
                    throw std::runtime_error("launcher unavailable");
                ++m->opens;
            },
            [m](const std::string& id, bool clean) {
                std::lock_guard l(m->mutex);
                m->installed.erase(id);
                m->tasks.erase(id);
                ++m->removes;
                m->clean = clean;
                m->removedId = id;
            },
            [m](const Artifact& a, Region r, std::stop_token) {
                std::lock_guard l(m->mutex);
                ++m->probes;
                m->probeRegion = r;
                m->probedArtifact = a;
                return std::vector<Probe>{{a.global.front(), true, 42, 2000000}, {a.cn.front(), false, 0, 0}};
            }};
}
std::shared_ptr<Model> model() {
    auto m = std::make_shared<Model>();
    m->catalog.version = 8;
    std::vector<std::string> ids{"vlc", "wechat", "qq", "gimp", "inkscape", "alacritty"};
    std::vector<std::string> en{"VLC", "WeChat", "QQ", "GIMP", "Inkscape", "Alacritty"};
    std::vector<std::string> zh{"VLC 媒体播放器",    "微信",          "QQ", "GIMP 图像编辑器",
                                "Inkscape 矢量绘图", "Alacritty 终端"};
    std::vector<std::string> cats{"media",    "communication", "communication",
                                  "graphics", "graphics",      "utilities"};
    // Representative catalog metadata; payloads are recipe files, not app binaries.
    std::vector<std::string> publishers{"VideoLAN",     "Tencent",          "Tencent",
                                        "GIMP Project", "Inkscape Project", "Alacritty Project"};
    std::vector<std::string> versions{"3.0.24", "4.1.13.29", "3.2.35-2026-11-03", "3.2.8", "1.4.4", "0.17.0"};
    std::vector<std::string> licenses{"GPL-2.0-or-later", "Proprietary",      "Proprietary",
                                      "GPL-3.0-or-later", "GPL-3.0-or-later", "Apache-2.0"};
    std::vector<std::uint64_t> sizes{7459, 1576, 2279, 9075, 5243, 4854};
    for (size_t n = 0; n < ids.size(); ++n) {
        App a;
        a.appId = ids[n];
        a.nameEn = en[n];
        a.nameZh = zh[n];
        a.publisher = publishers[n];
        a.version = versions[n];
        a.category = cats[n];
        a.license = licenses[n];
        a.lastVerifiedDate = "2026-12-11";
        a.requiresConsent = n == 1 || n == 2;
        a.redistribution = a.requiresConsent ? "Publisher terms apply."
                                             : "Application remains subject to its upstream license.";
        a.aliases = {en[n], zh[n]};
        // A full revision-pinned URL must fit the narrowest settings viewport.
        const std::string global = a.appId == "gimp"
                                       ? std::string("https://raw.githubusercontent.com/NixOS/nixpkgs/") +
                                             NH_NIXPKGS_REV + "/pkgs/applications/graphics/gimp/default.nix"
                                       : "https://global.example.test/recipes/" + a.appId + ".nix";
        a.artifacts.push_back({hostArch(),
                               "nixpkgs-attr",
                               "",
                               sizes[n],
                               {"https://cn.example.test/recipes/" + a.appId + ".nix"},
                               {global}});
        m->catalog.apps.push_back(a);
    }
    m->installed = {{"vlc", "3.0.23"}, {"gimp", "3.2.8"}, {"retired-app", "2.0.0"}};
    m->tasks = {{"wechat", {TaskState::Running, 788, 1576, {}}},
                {"qq", {TaskState::Paused, 512, 2279, "network timeout"}},
                {"inkscape", {TaskState::Cancelled, 0, 0, {}}}};
    return m;
}
std::string geometryDescription(const QWidget& w) {
    QString text;
    if (auto* button = qobject_cast<const QAbstractButton*>(&w))
        text = button->text();
    else if (auto* label = qobject_cast<const QLabel*>(&w))
        text = label->text();
    const auto r = w.geometry();
    return QString("%1 name=\"%2\" text=\"%3\" geometry=(%4,%5 %6x%7)")
        .arg(w.metaObject()->className(), w.objectName(), text)
        .arg(r.x())
        .arg(r.y())
        .arg(r.width())
        .arg(r.height())
        .toStdString();
}
void geometry(QWidget& w, bool widths = true) {
    auditAppearance(w);
    settle(60); // Let queued task updates and Qt layout requests reach a stable frame.
    for (auto* area : w.findChildren<QScrollArea*>())
        if (area->isVisibleTo(&w) && area->widget())
            require(area->widget()->width() <= area->viewport()->width(),
                    "Store content overflows the viewport horizontally");
    for (auto* b : w.findChildren<QPushButton*>())
        if (b->isVisibleTo(&w)) {
            require(b->width() >= b->fontMetrics().horizontalAdvance(b->text()) + 16,
                    "Clipped action: " + b->text().toStdString());
            require(b->height() >= b->fontMetrics().height() + 8,
                    "Short action: " + b->objectName().toStdString() + " " + b->text().toStdString() +
                        " height=" + std::to_string(b->height()) +
                        " font=" + std::to_string(b->fontMetrics().height()));
            const QFontMetricsF metrics(b->font());
            require(b->width() >= metrics.horizontalAdvance(b->text()) + 16 &&
                        b->height() >= metrics.height() + 8,
                    "Action clips fractional font metrics");
        }
    for (auto* label : w.findChildren<QLabel*>())
        if (label->isVisibleTo(&w) && !label->text().isEmpty()) {
            require(label->width() > 20, "Label has no room: " + label->text().toStdString());
            int need = label->heightForWidth(label->width());
            require(need < 0 || label->height() >= need,
                    "Clipped label: " + label->text().toStdString() + " actual=" +
                        std::to_string(label->height()) + " required=" + std::to_string(need));
        }
    for (auto* parent : w.findChildren<QWidget*>()) {
        if (!parent->layout())
            continue;
        auto kids = parent->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
        for (auto* child : kids)
            if (child->isVisibleTo(&w) && !child->isWindow() && parent->layout()->indexOf(child) >= 0 &&
                !parent->rect().contains(child->geometry()))
                throw std::runtime_error("Control outside layout: " + geometryDescription(*child) +
                                         " parent=" + geometryDescription(*parent) +
                                         " window=" + geometryDescription(w));
        for (int i = 0; i < kids.size(); ++i)
            for (int j = i + 1; j < kids.size(); ++j)
                if (kids[i]->isVisibleTo(&w) && kids[j]->isVisibleTo(&w))
                    require(!kids[i]->geometry().intersects(kids[j]->geometry()),
                            "Overlapping rows or controls: " + geometryDescription(*kids[i]) + " and " +
                                geometryDescription(*kids[j]) + " parent=" + geometryDescription(*parent));
    }
    if (auto* categories = w.findChild<QWidget*>("categories"); categories && categories->isVisibleTo(&w)) {
        auto pills = categories->findChildren<QPushButton*>();
        int natural = 0;
        for (auto* pill : pills) {
            natural += pill->sizeHint().expandedTo(pill->minimumSize()).width();
            require(pill->width() == pill->sizeHint().expandedTo(pill->minimumSize()).width(),
                    "Category stretched into a grid button");
            require(categories->rect().contains(pill->geometry()), "Category outside container");
        }
        natural += (pills.size() - 1) * categories->layout()->spacing();
        if (natural <= categories->width())
            for (auto* pill : pills)
                require(pill->y() == pills.front()->y(), "Categories did not use one compact row");
        else
            require(pills.back()->y() > pills.front()->y(), "Categories did not wrap");
    }
    if (widths && dynamic_cast<StoreWindow*>(&w)) {
        const auto original = w.size();
        for (int width : {640, 700}) {
            w.resize(width, 760);
            settle();
            require(w.width() == width, "Window minimum width grew");
            geometry(w, false);
        }
        w.resize(original);
        settle();
        geometry(w, false);
    }
}
void categoryReflow(bool zh, Appearance theme) {
    QWidget filters;
    auto* layout = new FlowLayout(&filters);
    applyTheme(&filters, theme);
    for (const auto& name : zh ? QStringList{"全部", "多媒体", "通讯", "图形", "工具"}
                               : QStringList{"All apps", "Multimedia", "Communication", "Graphics", "Utilities"})
        layout->addWidget(new QPushButton(name));
    filters.resize(280, 220);
    filters.show();
    geometry(filters);
    const auto pills = filters.findChildren<QPushButton*>();
    require(pills.back()->y() > pills.front()->y(), "Narrow category row did not reflow");
    for (auto* pill : pills)
        require(filters.rect().contains(pill->geometry()), "Wrapped category clipped");
    filters.resize(1100, 220);
    settle();
    geometry(filters);
    for (auto* pill : pills)
        require(pill->y() == pills.front()->y(), "Wide category row did not compact");
}
} // namespace
#include "ui_batch_rollback.h"
#include "ui_diagnostics.h"
#include "ui_diagnostics_scale.h"
#include "ui_storage_mirrors.h"
#include "ui_wave15.h"
int main(int argc, char** argv) {
    try {
        if (argc == 5 && QByteArray(argv[1]) == "--wave15-dpr")
            return wave15DisplayMain(argc, argv);
        if (argc == 5 && QByteArray(argv[1]) == "--storage-mirror-dpr")
            return storageMirrorDisplayMain(argc, argv);
        if (argc == 5 && QByteArray(argv[1]) == "--diagnostics-dpr")
            return diagnosticsDisplayMain(argc, argv);
        auto tests = qEnvironmentVariable("MYGIT_TESTS_DIR");
        require(!tests.isEmpty(), "MYGIT_TESTS_DIR required");
        auto home = tests + "/ui-isolated";
        QDir().mkpath(home + "/tmp");
        qputenv("HOME", home.toUtf8());
        qputenv("XDG_CONFIG_HOME", (home + "/config").toUtf8());
        qputenv("XDG_DATA_HOME", (home + "/data").toUtf8());
        qputenv("XDG_CACHE_HOME", (home + "/cache").toUtf8());
        qputenv("TMPDIR", (home + "/tmp").toUtf8());
        qputenv("QT_QPA_PLATFORM", "offscreen");
        QApplication app(argc, argv);
        app.setOrganizationName("NixHarborUITests");
        app.setApplicationName("NixHarborUITests");
        auto config = home + "/config";
        QDir().mkpath(config);
        auto evidence = qEnvironmentVariable("MYGIT_EVIDENCE_DIR") + "/screenshots/ui-review";
        require(!qEnvironmentVariable("MYGIT_EVIDENCE_DIR").isEmpty(), "MYGIT_EVIDENCE_DIR required");
        QDir().mkpath(evidence);
        if (argc == 2 && QByteArray(argv[1]) == "--settings-matrix") {
            storageMirrorDisplayProcesses(tests, qEnvironmentVariable("MYGIT_EVIDENCE_DIR") + "/screenshots");
            return 0;
        }
        if (argc == 2 && QByteArray(argv[1]) == "--wave15-matrix") {
            wave15Matrix(verifiedCatalog(home + "/catalog-state"), config,
                         qEnvironmentVariable("MYGIT_EVIDENCE_DIR") + "/screenshots");
            wave15DisplayProcesses(tests, qEnvironmentVariable("MYGIT_EVIDENCE_DIR") + "/screenshots");
            return 0;
        }
        diagnosticsDisplayProcesses(tests, evidence);
        QFont base = app.font();
        if (base.pointSizeF() <= 0)
            base.setPointSizeF(12);
        auditSystemAppearance();
        const auto signedCatalog = verifiedCatalog(home + "/catalog-state");
        for (const auto [theme, zh] : {std::pair{Appearance::Light, false}, {Appearance::Light, true},
                                     {Appearance::Dark, false}, {Appearance::Dark, true}})
            for (double scale : {1., 1.35}) {
                QSettings prefs(config + "/preferences.ini", QSettings::IniFormat);
                prefs.setValue("language", zh ? "zh_CN" : "en");
                prefs.setValue("region", 2);
                prefs.setValue("appearance", appearanceName(theme));
                prefs.sync();
                QFont f = base;
                f.setPointSizeF(base.pointSizeF() * scale);
                app.setFont(f);
                categoryReflow(zh, theme);
                const auto w11 = evidence + "/" + appearanceName(theme) + "-" + (zh ? "zh_CN" : "en") +
                                 (scale == 1. ? "" : "-135");
                diagnosticsMatrix(zh, config + "/preferences.ini",
                                  w11 + "-w12-settings-diagnostics.png", theme == Appearance::Light && scale == 1.);
                // All 12 signed apps: rows, icons, details, Update All and rollback per configuration.
                wave11Matrix(signedCatalog, zh, config + "/preferences.ini", w11,
                             (theme == Appearance::Light && !zh && scale == 1.) ||
                                 (theme == Appearance::Dark && zh && scale != 1.));
                auto m = model();
                auto api = services(m);
                api.preferencesFile = (config + "/preferences.ini").toStdString();
                StoreWindow w(api);
                w.resize(1120, 980);
                w.show();
                until([&] {
                    return currentWidget<QPushButton>(w, "install_alacritty") &&
                           currentWidget<QLabel>(w, "bytes_wechat") &&
                           currentWidget<QProgressBar>(w, "progress_wechat") &&
                           currentWidget<QPushButton>(w, "cancel_wechat");
                }, "Collection and initial running-task snapshot did not load");
                settle();
                require(button(w, "discover")->text() == (zh ? "探索" : "Discover"),
                        "Wrong navigation language");
                require(button(w, "myapps")->text() == (zh ? "我的应用" : "My Apps"),
                        "Wrong library navigation");
                require(button(w, "settings")->text() == (zh ? "设置" : "Settings"),
                        "Wrong settings navigation");
                require(w.findChild<QLabel*>("page_title")->text() == (zh ? "探索应用" : "Discover apps"),
                        "Wrong page title");
                require(currentWidget<QLabel>(w, "bytes_wechat")->text() ==
                            (zh ? "788 字节 / 1.54 KiB" : "788 bytes of 1.54 KiB"),
                        "Small recipe bytes rounded away");
                require(button(w, "cancel_wechat")->text() == (zh ? "取消" : "Cancel"),
                        "Missing running state");
                require(button(w, "install_qq")->text() == (zh ? "重试" : "Retry"), "Missing retry state");
                geometry(w);
                auto suffix = appearanceName(theme) + "-" + QString(zh ? "zh_CN" : "en") +
                              (scale == 1. ? "" : "-135");
                shot(w, evidence + "/" + suffix + ".png");
                w.resize(640, 760);
                settle();
                geometry(w);
                shot(w, evidence + "/" + suffix + "-narrow.png");
                w.resize(1120, 980);
                settle();
                auto transfer = [&](std::uint64_t done, std::uint64_t total, const QString& expected) {
                    {
                        std::lock_guard l(m->mutex);
                        m->tasks["wechat"] = {TaskState::Running, done, total, {}};
                    }
                    until([&] {
                        auto* bytes = currentWidget<QLabel>(w, "bytes_wechat");
                        return bytes && bytes->text() == expected &&
                               currentWidget<QProgressBar>(w, "progress_wechat") &&
                               currentWidget<QPushButton>(w, "cancel_wechat");
                    }, "Transfer presentation did not refresh");
                };
                transfer(20, 100, zh ? "20 字节 / 100 字节" : "20 bytes of 100 bytes");
                transfer(1024, 2048, zh ? "1.00 KiB / 2.00 KiB" : "1.00 KiB of 2.00 KiB");
                transfer(1048576, 2097152, zh ? "1.00 MiB / 2.00 MiB" : "1.00 MiB of 2.00 MiB");
                for (auto total : {1576, 0}) {
                    transfer(total, total, zh ? "正在准备应用" : "Preparing app");
                    auto* progress = currentWidget<QProgressBar>(w, "progress_wechat");
                    require(progress && progress->minimum() == 0 && progress->maximum() == 0,
                            "Build shown as completed transfer");
                    require(button(w, "cancel_wechat")->isEnabled() &&
                                !w.findChild<QPushButton*>("open_wechat"),
                            "Build shown as installed");
                    geometry(w);
                }
                transfer(788, 1576, zh ? "788 字节 / 1.54 KiB" : "788 bytes of 1.54 KiB");
                {
                    std::lock_guard l(m->mutex);
                    m->tasks["qq"].error = "Insufficient disk space: need 1234567 more bytes (1.18 MiB)";
                }
                until(
                    [&] {
                        auto* card = currentWidget<QWidget>(w, "app_qq");
                        if (!card)
                            return false;
                        for (auto* l : card->findChildren<QLabel*>())
                            if (l->text().contains("1,234,567"))
                                return true;
                        return false;
                    },
                    "Exact disk deficit missing from card");
                auto* diskCard = currentWidget<QWidget>(w, "app_qq");
                require(diskCard, "Current QQ card missing after disk-deficit snapshot");
                bool localized = false;
                for (auto* l : diskCard->findChildren<QLabel*>())
                    if (l->text().contains(zh ? "还需释放 1,234,567 字节" : "Free 1,234,567 more bytes"))
                        localized = true;
                require(localized, "Disk deficit was not localized");
                geometry(w);
                click(w, "cancel_wechat");
                until([&] { return w.findChild<QPushButton*>("install_wechat"); },
                      "WeChat install action missing after cancellation");
                for (const auto& [id, url] : {
                         std::pair{"qq", "https://zc.qq.com/chs/agreement1_chs.html"},
                         std::pair{"wechat", "https://weixin.qq.com/cgi-bin/readtemplate?lang=zh_CN&t=weixin_agreement&s=default"}}) {
                    click(w, qPrintable(QString("install_") + id));
                    auto* consent = w.findChild<QMessageBox*>();
                    require(consent, "Publisher consent missing");
                    publisherAgreement(*consent, QUrl(url, QUrl::StrictMode));
                    const auto& app = m->catalog.apps[id == std::string("qq") ? 2 : 1];
                    QTextDocument text;
                    text.setHtml(consent->text());
                    require(text.toPlainText().contains(QString::fromStdString(app.license)) &&
                                text.toPlainText().contains(QString::fromStdString(app.redistribution)),
                            "Publisher licensing/redistribution metadata missing");
                    geometry(*consent);
                    shot(*consent, evidence + "/" + suffix + "-" + id + "-consent.png");
                    bool rejected = false;
                    for (auto* b : consent->buttons())
                        if (consent->buttonRole(b) == QMessageBox::RejectRole) {
                            b->click();
                            rejected = true;
                            break;
                        }
                    require(rejected, "Publisher consent has no cancel action");
                    settle();
                    std::lock_guard l(m->mutex);
                    require(m->installs == 0, "Installed without accepting publisher terms");
                }
                auto* search = w.findChild<QLineEdit*>("search");
                search->setText("微信");
                settle();
                require(w.findChild<QWidget*>("app_wechat"), "Chinese alias missing");
                require(!w.findChild<QWidget*>("app_vlc"), "Search did not filter");
                search->setText("nothing-matches-here");
                settle();
                geometry(w);
                shot(w, evidence + "/" + suffix + "-empty-search.png");
                search->clear();
                settle();
                click(w, "category_graphics");
                require(!w.findChild<QWidget*>("app_vlc"), "Category did not filter");
                click(w, "category_");
                click(w, "myapps");
                geometry(w);
                require(w.findChild<QWidget*>("app_retired-app"), "Removed catalog app lost");
                require(button(w, "install_vlc")->text() == (zh ? "更新" : "Update"), "Update missing");
                require(!shown<QPushButton>(w, "update_all") && !shown<QLabel>(w, "update_banner"),
                        "Update All offered for a single update");
                shot(w, evidence + "/" + suffix + "-myapps.png");
                click(w, "open_vlc");
                until(
                    [&] {
                        std::lock_guard l(m->mutex);
                        return m->opens == 1;
                    },
                    "Launcher not called");
                {
                    std::lock_guard l(m->mutex);
                    m->failOpen = true;
                }
                click(w, "open_vlc");
                until([&] { return w.findChild<QMessageBox*>(); }, "Thrown launcher error was lost");
                auto* failure = w.findChild<QMessageBox*>();
                require(failure->detailedText().contains("launcher"), "Error diagnostics missing");
                geometry(*failure);
                failure->accept();
                settle();
                {
                    std::lock_guard l(m->mutex);
                    m->failOpen = false;
                    m->tasks["vlc"] = {TaskState::Paused, 0, 100, "digest mismatch"};
                }
                until([&] {
                    auto* retry = shown<QPushButton>(w, "install_vlc");
                    return retry && retry->text() == (zh ? "重试" : "Retry");
                }, "Update failure missing");
                require(button(w, "open_vlc")->isEnabled(), "Failed update lost old app");
                geometry(w);
                shot(w, evidence + "/" + suffix + "-failed-update.png");
                require(w.findChild<QLabel*>("uninstall_note_vlc")->text() ==
                            (zh ? "保留个人文件。" : "Keeps personal files."),
                        "Keep-files note missing");
                click(w, "remove_vlc");
                require(!w.findChild<QDialog*>(), "Default uninstall opened a dialog");
                until(
                    [&] {
                        std::lock_guard l(m->mutex);
                        return m->removes == 1;
                    },
                    "One-click uninstall not called");
                {
                    std::lock_guard l(m->mutex);
                    require(!m->clean && m->removedId == "vlc",
                            "Default uninstall did not call uninstall(id,false)");
                    m->installed["vlc"] = "3.0.23";
                }
                until([&] { return w.findChild<QPushButton*>("remove_vlc"); }, "Restored app missing");
                click(w, "details_vlc");
                click(w, "detail_clear");
                auto* confirm = w.findChild<QMessageBox*>("clear_settings_confirmation");
                require(confirm, "Cleanup confirmation missing");
                require(confirm->defaultButton() == confirm->button(QMessageBox::No),
                        "Destructive confirmation default is unsafe");
                require(confirm->text().contains(home + "/config/vlc") &&
                            confirm->text().contains(home + "/cache/vlc"),
                        "Confirmation does not match Store cleanup directories");
                require(!confirm->text().contains("chat", Qt::CaseInsensitive) &&
                            !confirm->text().contains("聊天"),
                        "Cleanup promises chat deletion");
                geometry(*confirm);
                shot(*confirm, evidence + "/" + suffix + "-clear-settings.png");
                confirm->button(QMessageBox::No)->click();
                settle();
                {
                    std::lock_guard l(m->mutex);
                    require(m->removes == 1 && m->installed.contains("vlc"),
                            "Refused destructive confirmation uninstalled app");
                }
                require(w.findChild<QPushButton*>("detail_clear"), "Refusal did not preserve details");
                click(w, "detail_clear");
                confirm = w.findChild<QMessageBox*>("clear_settings_confirmation");
                confirm->button(QMessageBox::Yes)->click();
                settle();
                until(
                    [&] {
                        std::lock_guard l(m->mutex);
                        return m->removes == 2;
                    },
                    "Confirmed cleanup not called");
                {
                    std::lock_guard l(m->mutex);
                    require(m->clean && m->removedId == "vlc",
                            "Confirmed cleanup did not call uninstall(id,true)");
                    m->installed["vlc"] = "3.0.23";
                }
                until([&] { return w.findChild<QPushButton*>("open_vlc"); }, "Restored app missing");
                click(w, "details_gimp");
                click(w, "detail_clear");
                confirm = w.findChild<QMessageBox*>("clear_settings_confirmation");
                require(confirm->text().contains(home + "/config/GIMP") &&
                            confirm->text().contains(home + "/cache/GIMP"),
                        "GIMP cleanup directory casing differs from Store");
                confirm->button(QMessageBox::No)->click();
                settle();
                qputenv("XDG_CONFIG_HOME", "");
                qputenv("XDG_CACHE_HOME", "");
                click(w, "detail_clear");
                confirm = w.findChild<QMessageBox*>("clear_settings_confirmation");
                require(confirm->text().contains(home + "/.config/GIMP") &&
                            confirm->text().contains(home + "/.cache/GIMP"),
                        "Empty XDG cleanup paths did not use Store fallbacks");
                confirm->button(QMessageBox::No)->click();
                settle();
                qputenv("XDG_CONFIG_HOME", (home + "/config").toUtf8());
                qputenv("XDG_CACHE_HOME", (home + "/cache").toUtf8());
                {
                    std::lock_guard l(m->mutex);
                    require(m->removes == 2 && m->installed.contains("gimp"), "Refused cleanup changed GIMP");
                }
                click(w, "settings");
                geometry(w);
                auto* appearance = w.findChild<QComboBox*>("appearance");
                require(appearance && !appearance->accessibleName().isEmpty(),
                        "Appearance selector unlabeled");
                require(appearance->currentIndex() == static_cast<int>(theme), "Appearance lost");
                appearance->setCurrentIndex(0);
                settle();
                require(QSettings(config + "/preferences.ini", QSettings::IniFormat)
                                .value("appearance")
                                .toString() == "auto",
                        "Automatic was not persisted");
                appearance->setCurrentIndex(theme == Appearance::Light ? 2 : 1);
                settle();
                require(w.property("resolvedAppearance").toString() ==
                            (theme == Appearance::Light ? "dark" : "light"),
                        "Appearance did not update live");
                appearance->setCurrentIndex(static_cast<int>(theme));
                settle();
                auto* region = w.findChild<QComboBox*>("region");
                require(region->currentIndex() == 2, "Region lost");
                auto* probeApp = w.findChild<QComboBox*>("probe_app");
                require(probeApp && !probeApp->accessibleName().isEmpty(), "Settings probe app unlabeled");
                probeApp->setCurrentIndex(probeApp->findData("gimp"));
                settle();
                require(w.findChild<QComboBox*>("probe_app")->currentText().contains("gimp"),
                        "Probe app not explicit");
                auto checkSettingsProbe = [&](int index, Region expected, int count) {
                    w.findChild<QComboBox*>("region")->setCurrentIndex(index);
                    click(w, "probe");
                    until(
                        [&] {
                            auto* l = w.findChild<QLabel*>("probe_results");
                            return l && l->text().contains("42");
                        },
                        "Direct Settings probe not displayed");
                    const auto result = w.findChild<QLabel*>("probe_results")->text();
                    require(result.contains(zh ? "最低延迟 42 毫秒" : "Best latency 42 ms") &&
                                result.contains(zh ? "最快下载 2.00 MB/秒" : "Best download 2.00 MB/s") &&
                                result.contains(zh ? "暂无可连接来源" : "No reachable sources"),
                            "Per-region reachability, latency or throughput missing");
                    {
                        std::lock_guard l(m->mutex);
                        require(m->probes == count && m->probeRegion == Region::Auto,
                                "Settings did not pass selected Region");
                        require(m->probedArtifact.arch == hostArch() &&
                                    m->probedArtifact.cn == m->catalog.apps[3].artifacts[0].cn &&
                                    m->probedArtifact.global == m->catalog.apps[3].artifacts[0].global,
                                "Settings did not probe selected app artifact");
                    }
                    require(!w.findChild<QMessageBox*>(), "Settings probe prompted for install");
                    geometry(w);
                };
                checkSettingsProbe(2, Region::Global, 1);
                checkSettingsProbe(1, Region::China, 2);
                shot(w, evidence + "/" + suffix + "-settings-probe.png");
                auto* language = w.findChild<QComboBox*>("language");
                language->setCurrentIndex(zh ? 0 : 1);
                settle();
                require(w.findChild<QComboBox*>("region")->currentIndex() == 1, "Language changed region");
                language = w.findChild<QComboBox*>("language");
                language->setCurrentIndex(zh ? 1 : 0);
                settle();
                shot(w, evidence + "/" + suffix + "-settings.png");
                click(w, "discover");
                click(w, "details_vlc");
                geometry(w);
                click(w, "probe");
                until(
                    [&] {
                        auto* l = w.findChild<QLabel*>("probe_results");
                        return l && l->text().contains("https://global.example.test/recipes/vlc.nix");
                    },
                    "Detail probe not displayed");
                {
                    std::lock_guard l(m->mutex);
                    require(m->probes == 3 && m->probeRegion == Region::China &&
                                m->probedArtifact.global == m->catalog.apps[0].artifacts[0].global,
                            "Detail did not reuse probe service");
                }
                shot(w, evidence + "/" + suffix + "-detail.png");
                click(w, "back");
                click(w, "install_alacritty");
                require(!w.findChild<QDialog*>(), "Primary install prompted without license consent");
                until(
                    [&] {
                        std::lock_guard l(m->mutex);
                        return m->installs == 1;
                    },
                    "Install not called");
                {
                    std::lock_guard l(m->mutex);
                    require(m->chosen == Region::China, "Selected region not used");
                }
                until([&] { return w.findChild<QPushButton*>("cancel_alacritty"); }, "Progress missing");
                click(w, "cancel_alacritty");
                until([&] {
                    auto* retry = shown<QPushButton>(w, "install_alacritty");
                    return retry && retry->isEnabled();
                }, "Retry after cancellation missing");
                {
                    std::lock_guard l(m->mutex);
                    m->installError = "Insufficient disk space: need 1234567 more bytes (1.18 MiB)";
                }
                click(w, "install_alacritty");
                until([&] { return w.findChild<QMessageBox*>(); }, "Disk deficit dialog missing");
                auto* disk = w.findChild<QMessageBox*>();
                require(disk->text().contains(zh ? "还需释放 1,234,567 字节" : "Free 1,234,567 more bytes"),
                        "Disk deficit dialog lost exact bytes");
                require(disk->button(QMessageBox::Ok)->text() == (zh ? "确定" : "OK"),
                        "Disk dialog button not localized");
                geometry(*disk);
                shot(*disk, evidence + "/" + suffix + "-disk-deficit.png");
                QPushButton* details = nullptr;
                for (auto* b : disk->findChildren<QPushButton*>())
                    if (b->text() == (zh ? "显示详情…" : "Show details…"))
                        details = b;
                require(details, "Localized details action missing");
                details->click();
                settle();
                geometry(*disk);
                require(details->text() == (zh ? "隐藏详情…" : "Hide details…"),
                        "Expanded details action not localized");
                require(disk->findChild<QTextEdit*>()->isVisible(), "Technical diagnostics unavailable");
                disk->accept();
                settle();
                {
                    std::lock_guard l(m->mutex);
                    m->failCatalog = true;
                }
                click(w, "settings");
                click(w, "reload_catalog");
                until(
                    [&] {
                        return w.findChild<QLabel*>("catalog_status")
                            ->text()
                            .contains(zh ? "暂不可用" : "unavailable");
                    },
                    "Catalog error missing");
                geometry(w);
                shot(w, evidence + "/" + suffix + "-catalog-error.png");
                click(w, "myapps");
                require(button(w, "open_vlc")->isEnabled(), "Catalog failure blocked installed app");
                {
                    std::lock_guard l(m->mutex);
                    m->installed.clear();
                    m->tasks.clear();
                }
                until([&] { return w.findChild<QPushButton*>("explore"); }, "Empty library missing");
                geometry(w);
                shot(w, evidence + "/" + suffix + "-empty-library.png");
                StoreWindow reopened(api);
                reopened.show();
                click(reopened, "settings");
                require(reopened.findChild<QComboBox*>("language")->currentIndex() == (zh ? 1 : 0),
                        "Language was not persisted");
                require(reopened.findChild<QComboBox*>("appearance")->currentIndex() == static_cast<int>(theme),
                        "Appearance was not persisted");
                require(reopened.findChild<QComboBox*>("region")->currentIndex() == 1,
                        "Region was not persisted");
            }
        {
            QSettings prefs(config + "/preferences.ini", QSettings::IniFormat);
            prefs.setValue("language", "en");
            prefs.setValue("region", 2);
            prefs.setValue("appearance", "light");
            prefs.sync();
            app.setFont(base);
            const auto file = config + "/preferences.ini";
            batchScenario(signedCatalog, file, evidence + "/w11-batch-fail-first.png", Batch::FailFirst);
            batchScenario(signedCatalog, file, evidence + "/w11-batch-fail-middle.png", Batch::FailMiddle);
            batchScenario(signedCatalog, file, evidence + "/w11-batch-stop.png", Batch::Stop);
            staleRollback(signedCatalog, file);
        }
        std::cout << "UI: Light/Dark, system changes, contrast, languages, scales, narrow layout, "
                     "library, actions, probes, preferences, catalog failures, 12 signed apps, "
                     "Update All and rollback passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "UI failure: " << e.what() << '\n';
        return 1;
    }
}
