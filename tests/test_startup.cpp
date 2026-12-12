// Exercise the default services, signature and real Qt event loop together.
#include "ui/store_window.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>

#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <iostream>
#include <sys/stat.h>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

template <class Condition> void awaitUi(Condition ready) {
    QElapsedTimer elapsed;
    elapsed.start();
    do {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        // The manual pump must dispatch deferred deletes normally handled by app.exec().
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        if (ready())
            return;
        QThread::msleep(10);
    } while (elapsed.elapsed() < 8000);
    throw std::runtime_error("Timed out waiting for the signed catalog in the store window");
}

void checkLanguage(const QString& language, const QString& appearance, const QString& preferences,
                   const QDir& evidence) {
    QSettings settings(preferences, QSettings::IniFormat);
    settings.setValue("language", language);
    settings.setValue("appearance", appearance);
    settings.sync();
    require(settings.status() == QSettings::NoError, "Cannot select test language");

    nh::ui::StoreWindow window;
    window.resize(1100, 860);
    window.show();
    auto visibleCard = [&](const QString& id) {
        const auto cards = window.findChildren<QFrame*>("app_" + id);
        for (auto* card : cards)
            if (card->isVisible())
                return true;
        return false;
    };
    awaitUi([&] { return visibleCard("vlc") && visibleCard("qq") && visibleCard("wechat"); });
    // Production services load the shipped signed catalog: every Wave11 app gets a row.
    for (const auto* id : {"vlc", "wechat", "qq", "gimp", "inkscape", "alacritty", "firefox", "libreoffice",
                           "vscodium", "obs-studio", "audacity", "thunderbird"})
        require(visibleCard(id), "Signed catalog app missing from the production storefront");
    window.findChild<QPushButton*>("settings")->click();
    awaitUi([&] {
        const auto* status = window.findChild<QLabel*>("catalog_status");
        return status && status->isVisible() && status->text().contains(QRegularExpression("\\b12 "));
    });
    awaitUi([&] {
        const auto* cache = window.findChild<QLabel*>("storage_cache");
        const auto* clear = window.findChild<QPushButton*>("clear_cache");
        return cache && clear && clear->isEnabled() && cache->text().contains(language == "en" ? "bytes" : "字节");
    });
    const auto* probe = window.findChild<QPushButton*>("probe");
    require(probe && probe->text() == (language == "en" ? "Test mirrors && recommend" : "一键测速并推荐"),
            "Production Settings is missing its regional recommendation action");
    require(window.findChild<QPushButton*>("remove_backups")->isEnabled(),
            "Production backup cleanup service is not connected");
    window.findChild<QPushButton*>("discover")->click();
    awaitUi([&] { return visibleCard("thunderbird"); });
    auto* discover = window.findChild<QPushButton*>("discover");
    require(discover && (language == "en" ? discover->text() == "Discover"
                                          : discover->text().contains(QRegularExpression("[\\p{Han}]"))),
            "Discover language did not change");
    const auto suffix = (appearance == "dark" ? QString("dark-") : QString()) + language;
    require(window.grab().save(evidence.filePath("store-" + suffix + ".png")),
            "Could not save the production storefront screenshot");
    if (appearance == "dark" && language == "en") {
        window.findChild<QPushButton*>("details_vlc")->click();
        awaitUi([&] { return window.findChild<QPushButton*>("back"); });
        require(window.grab().save(evidence.filePath("detail-dark-en.png")), "Could not save clean detail");
        window.findChild<QPushButton*>("back")->click();
        awaitUi([&] { return visibleCard("wechat"); });
    }
    if (appearance == "dark" && language == "zh_CN") {
        window.findChild<QPushButton*>("settings")->click();
        awaitUi([&] { return window.findChild<QComboBox*>("appearance"); });
        require(window.grab().save(evidence.filePath("settings-dark-zh_CN.png")),
                "Could not save clean settings");
        window.findChild<QPushButton*>("discover")->click();
        awaitUi([&] { return visibleCard("wechat"); });
    }
    const auto search = window.findChild<QLineEdit*>("search");
    require(search, "Search field missing");
    search->setText(language == "en" ? QStringLiteral("微信") : QStringLiteral("WeChat"));
    awaitUi([&] { return visibleCard("wechat") && !visibleCard("qq") && !visibleCard("vlc"); });
}
} // namespace

int main(int argc, char** argv) {
    try {
        ::umask(0002); // A shared group umask must still produce private store state.
        const auto testRoot = qEnvironmentVariable("MYGIT_TESTS_DIR");
        require(!testRoot.isEmpty(), "MYGIT_TESTS_DIR is required");
        QTemporaryDir home(testRoot + "/startup-XXXXXX");
        require(home.isValid(), "Could not create isolated test home");
        qputenv("HOME", home.path().toUtf8());
        qputenv("CFFIXED_USER_HOME", home.path().toUtf8());
        for (const auto name : {"XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME"})
            qputenv(name, (home.path() + "/" + name).toUtf8());
        QApplication application(argc, argv);
        application.setOrganizationName("NixHarbor");
        application.setApplicationName("NixHarbor");
        for (auto kind : {QStandardPaths::AppConfigLocation, QStandardPaths::AppLocalDataLocation,
                          QStandardPaths::CacheLocation}) {
            const auto path = QStandardPaths::writableLocation(kind);
            require(path.startsWith(home.path() + '/'), "Qt storage escaped the test home");
        }
        const auto prefs = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
        require(QDir().mkpath(prefs), "Could not create isolated preferences");
        const auto destination = qEnvironmentVariable("MYGIT_EVIDENCE_DIR");
        require(!destination.isEmpty(), "MYGIT_EVIDENCE_DIR is required");
        QDir images(destination + "/screenshots");
        require(images.mkpath("."), "Could not create evidence directory");
        for (const auto appearance : {"light", "dark"})
            for (const auto lang : {"en", "zh_CN"})
                checkLanguage(lang, appearance, prefs + "/preferences.ini", images);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
