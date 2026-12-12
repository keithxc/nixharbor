#pragma once
// Wave11 Discover checks against the real signed catalog. Included by test_ui.cpp after
// its require/settle/until/geometry helpers.
#include "ui/store_window.h"
#include <QDir>
#include <QFrame>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <algorithm>
#include <set>
#include <string>
#include <vector>
namespace {
void shot(QWidget& w, const QString& path) {
    require(w.grab().save(path), "Screenshot failed");
}
const std::vector<std::string> kWave11Apps{"vlc",       "wechat",  "qq",          "gimp",
                                           "inkscape",  "alacritty", "firefox",   "libreoffice",
                                           "vscodium",  "obs-studio", "audacity", "thunderbird"};
QString q(const std::string& value) {
    return QString::fromStdString(value);
}
// Rebuilt pages hide old widgets before deleteLater, so only visible matches count.
template <class T = QWidget> T* shown(QWidget& root, const QString& name) {
    for (auto* child : root.findChildren<T*>(name))
        if (child->isVisibleTo(&root))
            return child;
    return nullptr;
}
bool hasText(QWidget& root, const QString& needle) {
    for (auto* label : root.findChildren<QLabel*>())
        if (label->isVisibleTo(&root) && label->text().contains(needle))
            return true;
    return false;
}
QImage iconImage(QWidget& root) {
    for (auto* label : root.findChildren<QLabel*>())
        if (label->isVisibleTo(&root) && !label->pixmap().isNull())
            return label->pixmap().toImage();
    return {};
}
bool han(const QString& text) {
    static const QRegularExpression pattern("[\\p{Han}]");
    return text.contains(pattern);
}
QString displayName(const App& app, bool zh) {
    return q(zh && !app.nameZh.empty() ? app.nameZh : app.nameEn);
}
void quick(QWidget& w, const QString& name) {
    auto* b = shown<QPushButton>(w, name);
    require(b && b->isEnabled(), "Missing or disabled action: " + name.toStdString());
    b->click();
    settle(30);
}
bool allRows(QWidget& w, const Catalog& c) {
    for (const auto& app : c.apps)
        if (!shown<QFrame>(w, "app_" + q(app.appId)))
            return false;
    return !c.apps.empty();
}
Catalog verifiedCatalog(const QString& state) {
    require(QDir().mkpath(state), "Cannot create catalog state");
    // The embedded trust anchor verifies the shipped signature before any UI sees the apps.
    auto c = loadCatalog(NH_CATALOG_DIR, state.toStdString());
    require(c.apps.size() == kWave11Apps.size(),
            "Signed catalog must contain twelve apps, found " + std::to_string(c.apps.size()));
    static const QRegularExpression digest("^[0-9a-f]{64}$"), date("^\\d{4}-\\d{2}-\\d{2}$");
    std::set<std::string> ids;
    for (const auto& app : c.apps) {
        require(ids.insert(app.appId).second, "Duplicate catalog app " + app.appId);
        for (const auto* field : {&app.nameEn, &app.nameZh, &app.publisher, &app.version, &app.category,
                                  &app.license, &app.redistribution, &app.lastVerifiedDate})
            require(!field->empty(), "Incomplete catalog details for " + app.appId);
        require(han(q(app.nameZh)) || q(app.nameZh) == q(app.nameEn),
                "Chinese name is neither localized nor the brand name: " + app.appId);
        require(date.match(q(app.lastVerifiedDate)).hasMatch(), "Bad verification date for " + app.appId);
        require(app.requiresConsent == (app.license == "Proprietary"),
                "Publisher consent does not follow the proprietary license for " + app.appId);
        for (const auto* arch : {"x86_64-linux", "aarch64-linux"}) {
            const auto* artifact = artifactFor(app, arch);
            require(artifact, "Missing " + std::string(arch) + " artifact for " + app.appId);
            require(artifact->size > 0 && digest.match(q(artifact->sha256)).hasMatch(),
                    "Artifact size or SHA-256 missing for " + app.appId);
            require(!artifact->cn.empty() && !artifact->global.empty(), "Mirror list empty for " + app.appId);
            for (const auto* urls : {&artifact->cn, &artifact->global})
                for (const auto& url : *urls)
                    require(url.rfind("https://", 0) == 0, "Non-HTTPS source for " + app.appId);
        }
    }
    require(ids == std::set<std::string>(kWave11Apps.begin(), kWave11Apps.end()),
            "Signed catalog app IDs differ from the Wave11 collection");
    return c;
}
// Every row shows the catalog's own name, publisher, version, icon and actions.
void discoverCards(StoreWindow& w, const Catalog& c, bool zh, const std::map<std::string, std::string>& installed) {
    std::vector<QImage> icons;
    for (const auto& app : c.apps) {
        const auto id = q(app.appId);
        auto* card = shown<QFrame>(w, "app_" + id);
        require(card, "Discover row missing: " + app.appId);
        require(hasText(*card, displayName(app, zh)), "Row name missing: " + app.appId);
        require(hasText(*card, q(app.publisher)) && hasText(*card, q(app.version)),
                "Row publisher/version missing: " + app.appId);
        require(shown<QPushButton>(*card, "details_" + id), "Row details action missing: " + app.appId);
        if (!installed.contains(app.appId)) {
            auto* install = shown<QPushButton>(*card, "install_" + id);
            require(install && install->isEnabled(), "Row install action unavailable: " + app.appId);
            if (!app.requiresConsent)
                require(hasText(*card, q(app.license)), "Row license missing: " + app.appId);
        } else
            require(shown<QPushButton>(*card, "open_" + id), "Installed row cannot open: " + app.appId);
        const auto icon = iconImage(*card);
        require(!icon.isNull() && icon.width() >= 32 && icon.height() >= 32, "Row icon missing: " + app.appId);
        for (size_t n = 0; n < icons.size(); ++n)
            require(icons[n] != icon, "App icon is not distinct: " + app.appId + " matches " + c.apps[n].appId);
        icons.push_back(icon);
    }
}
void categoryCoverage(StoreWindow& w, const Catalog& c, bool zh) {
    std::set<std::string> categories;
    for (const auto& app : c.apps)
        categories.insert(app.category);
    size_t total = 0;
    for (const auto& category : categories) {
        const auto name = "category_" + q(category);
        auto* pill = shown<QPushButton>(w, name);
        require(pill, "No category filter for " + category);
        require(han(pill->text()) == zh && pill->text() != q(category),
                "Category label is not localized: " + category);
        quick(w, name);
        for (const auto& app : c.apps) {
            const bool visible = shown<QFrame>(w, "app_" + q(app.appId));
            require(visible == (app.category == category), "Category filter wrong for " + app.appId);
            total += visible;
        }
    }
    require(total == c.apps.size(), "Categories do not cover every app exactly once");
    quick(w, "category_");
    require(allRows(w, c), "All apps filter lost rows");
}
void searchAll(StoreWindow& w, const Catalog& c, bool zh) {
    auto* search = shown<QLineEdit>(w, "search");
    require(search, "Search field missing");
    for (const auto& app : c.apps) {
        search->setText(zh ? q(app.nameZh) : q(app.nameEn));
        settle(20);
        require(shown<QFrame>(w, "app_" + q(app.appId)), "Search by display name failed: " + app.appId);
    }
    search->clear();
    settle(30);
    require(allRows(w, c), "Clearing search lost rows");
}
// Grows the real window until the scroll content fits, so the image shows all 12 rows.
void fullLength(StoreWindow& w, const Catalog& c, const QString& path, int width) {
    const auto original = w.size();
    w.resize(width, original.height());
    settle(40);
    QScrollArea* area = nullptr;
    for (auto* candidate : w.findChildren<QScrollArea*>())
        if (candidate->isVisibleTo(&w) && candidate->widget())
            area = candidate;
    require(area, "Discover scroll area missing");
    for (int pass = 0; pass < 5; ++pass) {
        const int want = w.height() - area->viewport()->height() + area->widget()->height();
        if (want <= w.height())
            break;
        w.resize(width, want);
        settle(40);
    }
    auto* content = area->widget();
    const bool fitted = content->height() <= area->viewport()->height() + 1;
    for (const auto& app : c.apps) {
        auto* card = shown<QFrame>(w, "app_" + q(app.appId));
        require(card, "Full-length overview lost " + app.appId);
        const QRect inContent(card->mapTo(content, QPoint()), card->size());
        require(content->rect().contains(inContent), "Row outside overview content: " + app.appId);
        if (fitted)
            require(area->viewport()->rect().contains(QRect(card->mapTo(area->viewport(), QPoint()), card->size())),
                    "Row outside expanded viewport: " + app.appId);
    }
    if (fitted)
        shot(w, path);
    else {
        // Platform refused the tall window: render the complete scroll content instead.
        QPixmap image(content->size());
        image.fill(w.palette().color(QPalette::Window));
        content->render(&image);
        require(image.save(path), "Full-length screenshot failed");
    }
    w.resize(original);
    settle(40);
}
void detailPages(StoreWindow& w, const Catalog& c, bool zh, const QString& shots) {
    const auto wide = w.size();
    for (const auto& app : c.apps) {
        const auto id = q(app.appId);
        quick(w, "details_" + id);
        require(shown<QPushButton>(w, "back"), "Detail page did not open: " + app.appId);
        for (const auto& value : {displayName(app, zh), q(app.publisher), q(app.version), q(app.license),
                                  q(app.lastVerifiedDate), q(app.redistribution)})
            require(hasText(w, value), "Detail lacks catalog value '" + value.toStdString() + "' for " + app.appId);
        require(!iconImage(w).isNull(), "Detail icon missing: " + app.appId);
        require(shown<QPushButton>(w, "detail_install") || shown<QPushButton>(w, "detail_open"),
                "Detail primary action missing: " + app.appId);
        require(shown<QPushButton>(w, "probe"), "Detail connection check missing: " + app.appId);
        geometry(w, false);
        if (!shots.isEmpty())
            shot(w, shots + "-w11-detail-" + id + ".png");
        w.resize(640, 760);
        settle(40);
        geometry(w, false);
        w.resize(wide);
        settle(30);
        quick(w, "back");
    }
    require(allRows(w, c), "Returning from details lost rows");
}
// Qt offscreen exposes separate native windows. Composite the pixel grabs at
// their actual client-area positions and keep the standalone dialog as evidence.
void composite(QWidget& window, QWidget& dialog, const QString& path) {
    QPixmap base = window.grab();
    const auto top = dialog.grab();
    require(!base.isNull() && !top.isNull(), "Dialog capture failed");
    QPainter painter(&base);
    painter.drawPixmap(dialog.mapToGlobal(QPoint()) - window.mapToGlobal(QPoint()), top);
    painter.end();
    require(base.save(path + ".png") && top.save(path + "-only.png"), "Dialog capture save failed");
}
} // namespace
