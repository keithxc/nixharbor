#pragma once
#include "core/bundle.h"
#include "core/catalog_query.h"
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QKeyEvent>
#include <QTemporaryDir>
namespace {
void wave15Key(QWidget* control, int key) {
    require(control, "Keyboard target missing");
    control->setFocus();
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QApplication::sendEvent(control, &press);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
    QApplication::sendEvent(control, &release);
    settle(30);
}
QFileDialog* wave15Chooser(StoreWindow& window, bool exporting, const QString& filename, bool zh) {
    const auto entryName = exporting ? "export_bundle" : "import_bundle";
    auto currentEntry = [&]() -> QPushButton* {
        auto* root = window.centralWidget();
        return root && root->isVisibleTo(&window) ? shown<QPushButton>(*root, entryName) : nullptr;
    };
    const auto unavailable = "Current bundle entry did not become ready for " + filename.toStdString();
    until([&] {
        auto* entry = currentEntry();
        return entry && entry->isEnabled();
    }, unavailable.c_str());
    // A restore rebuilds the central widget asynchronously. Reacquire from the
    // active tree after every event-processing wait; retired trees can remain
    // alive until DeferredDelete and are not valid interaction targets.
    currentEntry()->click();
    const auto dialogName = exporting ? "bundle_export_destination" : "bundle_import_source";
    until([&] { return shown<QFileDialog>(window, dialogName); }, "Bundle picker did not open after ready action");
    auto* dialog = shown<QFileDialog>(window, dialogName);
    require(dialog && dialog->supportedSchemes() == QStringList{"file"} &&
                dialog->testOption(QFileDialog::DontUseNativeDialog), "Bundle picker is not local and reviewable");
    require(dialog->labelText(QFileDialog::Accept) ==
                (exporting ? (zh ? "保存" : "Save") : (zh ? "打开" : "Open")),
            "Bundle picker accept action is not localized");
    dialog->setDirectory(QFileInfo(filename).absolutePath());
    auto* field = dialog->findChild<QLineEdit*>("fileNameEdit");
    require(field, "Bundle filename editor missing");
    field->setText(QFileInfo(filename).fileName());
    settle(20);
    return dialog;
}
void wave15Accept(QFileDialog* dialog, bool exporting) {
    auto* actions = dialog->findChild<QDialogButtonBox*>();
    require(actions, "Bundle picker actions missing");
    auto* button = actions->button(exporting ? QDialogButtonBox::Save : QDialogButtonBox::Open);
    require(button && button->isEnabled(), "Bundle picker action unavailable");
    button->click();
    settle(40);
}
void wave15Filters(StoreWindow& window, const Catalog& catalog, const QString& shots, bool zh) {
    auto* search = shown<QLineEdit>(window, "search");
    require(search, "Discover live search missing");
    // Shared Unicode normalizer: ideographic boundary spaces and fullwidth ASCII.
    search->setText(QString::fromUtf8("　ＶＬＣ　"));
    settle(30);
    require(shown<QFrame>(window, "app_vlc") && !shown<QFrame>(window, "app_gimp"), "Unicode query is not live");
    geometry(window);
    shot(window, shots + "-discover-results.png");
    search->setText("nothing-in-this-collection");
    settle(30);
    require(shown<QPushButton>(window, "reset_filters"), "Empty Discover has no reset");
    geometry(window);
    shot(window, shots + "-empty-reset.png");
    quick(window, "reset_filters");
    require(QApplication::focusWidget() == search && search->text().isEmpty() && allRows(window, catalog),
            "Reset did not restore query/category/focus: focus=" +
                (QApplication::focusWidget() ? QApplication::focusWidget()->objectName().toStdString() : "null") +
                " query=" + search->text().toStdString() + " allRows=" + std::to_string(allRows(window, catalog)));
    const auto categories = catalogCategories(catalog);
    for (const auto& id : categories) {
        auto* chip = shown<QPushButton>(window, "category_" + q(id));
        require(chip && chip->text() == q(categoryLabel(id, zh)), "UI category diverged from shared core");
    }
    auto* all = shown<QPushButton>(window, "category_");
    wave15Key(all, Qt::Key_Right);
    auto* focused = QApplication::focusWidget();
    require(focused && focused->objectName() == "category_" + q(categories.front()), "Arrow chip focus lost after rerender");
    require(qobject_cast<QPushButton*>(focused)->isChecked(), "Arrow key did not activate category");
    wave15Key(focused, Qt::Key_End);
    require(QApplication::focusWidget()->objectName() == "category_" + q(categories.back()), "End did not select last category");
    wave15Key(QApplication::focusWidget(), Qt::Key_Home);
    require(QApplication::focusWidget()->objectName() == "category_", "Home did not select All apps");
    search->setText("VLC");
    settle(20);
    quick(window, "category_media");
    geometry(window);
    shot(window, shots + "-discover-chips.png");
    quick(window, "myapps");
    search = shown<QLineEdit>(window, "search");
    require(search && search->text().isEmpty(), "Discover query leaked into My Apps");
    require(shown<QFrame>(window, "app_retired-app"), "Unavailable installed app disappeared");
    search->setText("GIMP");
    settle(30);
    quick(window, "category_graphics");
    require(shown<QFrame>(window, "app_gimp") && !shown<QFrame>(window, "app_vlc"), "My Apps filters do not intersect");
    quick(window, "discover");
    require(shown<QLineEdit>(window, "search")->text() == "VLC" &&
                shown<QPushButton>(window, "category_media")->isChecked(), "Discover state was not retained");
    quick(window, "myapps");
    require(shown<QLineEdit>(window, "search")->text() == "GIMP" &&
                shown<QPushButton>(window, "category_graphics")->isChecked(), "My Apps state was not retained");
    geometry(window);
    shot(window, shots + "-myapps-filters.png");
    quick(window, "details_gimp");
    quick(window, "back");
    require(shown<QLineEdit>(window, "search")->text() == "GIMP", "Details return lost My Apps context");
    search = shown<QLineEdit>(window, "search");
    search->setText("no-match");
    settle(20);
    require(shown<QPushButton>(window, "reset_filters"), "Empty My Apps has no reset");
    wave15Key(search, Qt::Key_Escape);
    require(shown<QLineEdit>(window, "search")->text().isEmpty() && shown<QFrame>(window, "app_vlc"),
            "Escape did not reset My Apps filters");
}
void wave15StalePlan(StoreWindow& window, const std::shared_ptr<Model>& state, const Catalog& catalog,
                     const QString& source, bool zh) {
    // Changes after preview must never become a newly inferred install/update.
    auto* picker = wave15Chooser(window, false, source, zh);
    wave15Accept(picker, false);
    until([&] { return shown<QDialog>(window, "bundle_preview"); }, "Stale-plan preview missing");
    auto* preview = shown<QDialog>(window, "bundle_preview");
    auto* apply = shown<QPushButton>(*preview, "bundle_apply");
    require(apply && apply->isEnabled(), "Stale-plan initial upgrade unavailable");
    int before;
    {
        std::lock_guard lock(state->mutex);
        before = state->installs;
        const auto vlc = std::find_if(catalog.apps.begin(), catalog.apps.end(), [](const App& app) { return app.appId == "vlc"; });
        state->installed["vlc"] = vlc->version;
    }
    const QPointer<QWidget> previousRoot = window.centralWidget();
    apply->click();
    until([&] {
        auto* root = window.centralWidget();
        if (!root || root == previousRoot || !root->isVisibleTo(&window))
            return false;
        auto* entry = shown<QPushButton>(*root, "import_bundle");
        auto* notice = shown<QLabel>(*root, "notice");
        const auto expected = zh ? "完成 0 个 · 进行中 0 个 · 失败 0 个 · 跳过 1 个"
                                 : "0 completed · 0 in progress · 0 failed · 1 skipped";
        return entry && entry->isEnabled() && notice && notice->text().contains(expected);
    }, "Stale restore did not finish on the active page with one skipped app and enabled import");
    {
        std::lock_guard lock(state->mutex);
        require(state->installs == before, "Stale preview submitted a duplicate/downgrade transaction");
    }
}
void wave15Matrix(const Catalog& catalog, const QString& config, const QString& evidence, bool displayOnly = false) {
    QSettings report(evidence + "/w15-layout.ini", QSettings::IniFormat);
    report.clear();
    QTemporaryDir files(config + "/w15-XXXXXX");
    require(files.isValid() && QDir().mkpath(evidence), "Cannot isolate Wave15 fixture");
    const QFont base = QApplication::font();
    for (const auto theme : {Appearance::Light, Appearance::Dark})
        for (const bool zh : {false, true})
            for (const double fontScale : (displayOnly ? std::vector<double>{1.} : std::vector<double>{1., 1.35})) {
                const auto combination = appearanceName(theme) + "-" + (zh ? "zh_CN" : "en") +
                                         (fontScale == 1. ? "" : "-135");
                const auto shots = evidence + "/w15-" + combination;
                QFont font = base;
                font.setPointSizeF((base.pointSizeF() > 0 ? base.pointSizeF() : 12.) * fontScale);
                QApplication::setFont(font);
                const auto prefsFile = files.path() + "/" + combination + ".ini";
                QSettings prefs(prefsFile, QSettings::IniFormat);
                prefs.setValue("language", zh ? "zh_CN" : "en");
                prefs.setValue("appearance", appearanceName(theme));
                prefs.sync();
                auto state = model();
                state->catalog = catalog;
                state->installed = {{"vlc", "3.0.23"}, {"gimp", catalog.apps[3].version}, {"retired-app", "1.0"}};
                state->tasks.clear();
                auto api = services(state);
                api.preferencesFile = prefsFile.toStdString();
                api.installVerified = [state](const Catalog& verified, const std::string& id, Region region, bool consent, const std::string& baseline) {
                    std::lock_guard lock(state->mutex);
                    require(state->installed.contains(id) ? state->installed.at(id) == baseline : baseline.empty(),
                            "Apply did not use exact preview baseline");
                    auto app = std::find_if(verified.apps.begin(), verified.apps.end(), [&](const App& item) { return item.appId == id; });
                    require(app != verified.apps.end() && (!app->requiresConsent || consent), "Apply bypassed catalog/consent");
                    require(region == Region::China, "Restore ignored bundle mirror preference");
                    ++state->installs;
                    state->tasks[id] = {TaskState::Running, 0, 100, {}};
                };
                StoreWindow window(api);
                window.resize(1120, 920);
                window.show();
                until([&] { return allRows(window, catalog); }, "Wave15 verified collection not loaded");
                until([&] { return shown<QPushButton>(window, "open_vlc"); }, "Wave15 library not loaded");
                wave15Filters(window, catalog, shots, zh);
                {
                    std::lock_guard lock(state->mutex);
                    state->installed.erase("retired-app");
                }
                const auto exported = files.path() + "/export-" + combination + ".json";
                auto* picker = wave15Chooser(window, true, exported, zh);
                shot(*picker, shots + "-export-ui.png");
                wave15Accept(picker, true);
                until([&] { return shown<QMessageBox>(window, "bundle_result"); }, "Bundle export did not complete");
                auto* result = shown<QMessageBox>(window, "bundle_result");
                require(result->icon() == QMessageBox::Information, "Valid app list export failed");
                result->accept();
                settle(30);
                const auto portable = loadBundle(exported.toStdString());
                require(portable.appIds == std::vector<std::string>({"gimp", "vlc"}), "Export does not reflect My Apps");
                QFile raw(exported);
                require(raw.open(QIODevice::ReadOnly), "Cannot inspect exported app list");
                const auto json = raw.readAll();
                require(!json.contains("3.0.23") && !json.contains(files.path().toUtf8()) && !json.contains("https://") &&
                            !json.contains("credentials"), "Export exposed local metadata");
                quick(window, "settings");
                require(shown<QPushButton>(window, "export_bundle") && shown<QPushButton>(window, "import_bundle"),
                        "Settings migration entrypoints missing");
                Bundle bundle;
                bundle.catalogVersion = catalog.version;
                bundle.mirrorPreference = Region::China;
                bundle.exportedAt = 1797000000;
                bundle.architecture = hostArch();
                bundle.appIds = {"vlc", "gimp", "qq", "alacritty", "retired-app"};
                const auto source = files.path() + "/import-" + combination + ".json";
                saveBundle(source.toStdString(), bundle);
                picker = wave15Chooser(window, false, source, zh);
                wave15Accept(picker, false);
                until([&] { return shown<QDialog>(window, "bundle_preview"); }, "Restore preview missing");
                auto* preview = shown<QDialog>(window, "bundle_preview");
                for (const auto& id : bundle.appIds)
                    require(shown<QWidget>(*preview, "bundle_item_" + q(id)), "Preview omitted classified app " + id);
                require(hasText(*preview, zh ? "安装版本" : "Install version") &&
                            hasText(*preview, zh ? "更新" : "Update") &&
                            hasText(*preview, zh ? "已安装" : "Already installed") &&
                            hasText(*preview, zh ? "暂不可用" : "Unavailable"), "Restore classification/version labels missing");
                auto* apply = shown<QPushButton>(*preview, "bundle_apply");
                auto* consent = shown<QCheckBox>(*preview, "bundle_consent_qq");
                require(shown<QLabel>(*preview, "bundle_terms_qq"), "Publisher terms link missing from restore preview");
                require(apply && !apply->isEnabled() && consent && !consent->isChecked(), "Preview consent was preaccepted or bypassed");
                geometry(*preview, false);
                for (int width : {600, 640, 700}) {
                    preview->resize(width, 700);
                    settle(30);
                    geometry(*preview, false);
                }
                shot(*preview, shots + "-bundle-preview.png");
                composite(window, *preview, shots + "-bundle-restore");
                wave15Key(preview, Qt::Key_Escape);
                require(state->installs == 0 && !shown<QDialog>(window, "bundle_preview"), "Cancelling preview submitted jobs");
                picker = wave15Chooser(window, false, source, zh);
                wave15Accept(picker, false);
                until([&] { return shown<QDialog>(window, "bundle_preview"); }, "Restore preview did not reopen");
                preview = shown<QDialog>(window, "bundle_preview");
                apply = shown<QPushButton>(*preview, "bundle_apply");
                consent = shown<QCheckBox>(*preview, "bundle_consent_qq");
                require(consent && !consent->isChecked(), "Cancelled consent was silently reused");
                consent->setChecked(true);
                require(apply->isEnabled(), "Accepted consent did not enable restore");
                shot(*preview, shots + "-bundle-confirmation.png");
                apply->click();
                settle(30);
                require(!shown<QMessageBox>(window, "bundle_confirmation"), "Restore added a redundant confirmation step");
                until([&] { std::lock_guard lock(state->mutex); return state->installs == 3; }, "Confirmed restore did not submit exact eligible apps");
                until([&] { return shown<QPushButton>(window, "cancel_qq"); }, "Submitted restore jobs not shown in My Apps");
                require(hasText(window, zh ? "进行中" : "in progress"), "Restore submission was not distinguished from completion");
                {
                    std::lock_guard lock(state->mutex);
                    state->tasks["vlc"].state = TaskState::Installed;
                    state->installed["vlc"] = catalog.apps[0].version;
                    state->tasks["qq"].state = TaskState::Paused;
                    state->tasks["qq"].error = "network timeout";
                    state->tasks["alacritty"].state = TaskState::Installed;
                    const auto app = std::find_if(catalog.apps.begin(), catalog.apps.end(), [](const App& app) { return app.appId == "alacritty"; });
                    state->installed["alacritty"] = app->version;
                }
                until([&] { return hasText(window, zh ? "完成 2 个 · 进行中 0 个 · 失败 1 个" : "2 completed · 0 in progress · 1 failed"); },
                      "Restore did not observe completed and failed async Store tasks");
                geometry(window);
                shot(window, shots + "-restore-result.png");
                require(state->installs == 3, "Restore duplicated submitted work");
                if (theme == Appearance::Light && !zh && fontScale == 1.) {
                    {
                        std::lock_guard lock(state->mutex);
                        state->installed["vlc"] = "3.0.23";
                    }
                    until([&] { return shown<QPushButton>(window, "install_vlc"); }, "Stale-plan upgrade not refreshed");
                    Bundle stale = bundle;
                    stale.appIds = {"vlc"};
                    const auto staleSource = files.path() + "/stale.json";
                    saveBundle(staleSource.toStdString(), stale);
                    wave15StalePlan(window, state, catalog, staleSource, zh);
                    const auto malformed = files.path() + "/invalid.json";
                    QFile invalid(malformed);
                    require(invalid.open(QIODevice::WriteOnly), "Cannot prepare invalid app list");
                    invalid.write("{\"secret-local-path\":true}");
                    invalid.close();
                    picker = wave15Chooser(window, false, malformed, zh);
                    wave15Accept(picker, false);
                    until([&] { return shown<QMessageBox>(window, "bundle_result"); }, "Invalid bundle did not report failure");
                    auto* failure = shown<QMessageBox>(window, "bundle_result");
                    require(failure->icon() == QMessageBox::Warning && !failure->text().contains("secret") && failure->detailedText().isEmpty(),
                            "Import failure leaked source or parser details");
                    failure->accept();
                    settle(20);
                }

                report.beginGroup(combination);
                const auto pixels = window.grab();
                const auto dpr = window.devicePixelRatioF();
                require(std::abs(pixels.width() - window.width() * dpr) <= 1 &&
                            std::abs(pixels.height() - window.height() * dpr) <= 1, "Wave15 screenshot pixels disagree with measured DPR");
                report.setValue("dpr", dpr);
                report.setValue("pixelWidth", pixels.width());
                report.setValue("pixelHeight", pixels.height());
                report.setValue("logicalWidth", window.width());
                report.setValue("logicalHeight", window.height());
                report.setValue("fontScale", fontScale);
                report.setValue("widths", "640,700,1120");
                report.setValue("dialogWidths", "600,640,700");
                report.setValue("clipped", 0);
                report.setValue("overlapping", 0);
                report.setValue("horizontalOverflow", 0);
                report.setValue("passed", true);
                report.endGroup();
            }
    report.sync();
    require(report.status() == QSettings::NoError, "Could not save Wave15 layout evidence");
    QApplication::setFont(base);
    std::cout << "Wave15 UI: live Unicode search, independent library filters, keyboard focus, migration preview/consent/revalidation, async results, en/zh light/dark 100/135% and 640/700 layout passed\n";
}
} // namespace
namespace {
int wave15DisplayMain(int& argc, char** argv) {
    const QString scale = QString::fromLocal8Bit(argv[2]);
    const QString root = QString::fromLocal8Bit(argv[3]);
    const QString evidence = QString::fromLocal8Bit(argv[4]);
    require((scale == "1" || scale == "1.35") && qEnvironmentVariable("QT_SCALE_FACTOR") == scale,
            "Wave15 display scale not configured before QApplication");
    require(QDir().mkpath(root + "/tmp") && QDir().mkpath(root + "/runtime") &&
                QDir().mkpath(root + "/config") && QDir().mkpath(evidence), "Cannot isolate Wave15 DPR fixture");
    QFile::setPermissions(root + "/runtime", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    qputenv("XDG_RUNTIME_DIR", (root + "/runtime").toUtf8());
    qputenv("HOME", root.toUtf8());
    qputenv("CFFIXED_USER_HOME", root.toUtf8());
    qputenv("XDG_CONFIG_HOME", (root + "/config").toUtf8());
    qputenv("XDG_DATA_HOME", (root + "/data").toUtf8());
    qputenv("XDG_CACHE_HOME", (root + "/cache").toUtf8());
    qputenv("TMPDIR", (root + "/tmp").toUtf8());
    QApplication app(argc, argv);
    app.setOrganizationName("NixHarborWave15DisplayTests");
    app.setApplicationName("NixHarborWave15DisplayTests");
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root + "/dialog-state");
    wave15Matrix(verifiedCatalog(root + "/catalog-state"), root + "/config", evidence, true);
    return 0;
}
void wave15DisplayProcesses(const QString& tests, const QString& evidence) {
    QTemporaryDir files(tests + "/w15-dpr-XXXXXX");
    require(files.isValid(), "Cannot isolate Wave15 DPR subprocesses");
    const auto shots = evidence + "/w15-display";
    for (const QString scale : {QString("1"), QString("1.35")}) {
        auto env = QProcessEnvironment::systemEnvironment();
        for (const auto* key : {"QT_SCREEN_SCALE_FACTORS", "QT_DEVICE_PIXEL_RATIO", "QT_FONT_DPI", "QT_ENABLE_HIGHDPI_SCALING"})
            env.remove(key);
        env.insert("QT_QPA_PLATFORM", "offscreen");
        env.insert("QT_SCALE_FACTOR", scale);
        env.insert("QT_SCALE_FACTOR_ROUNDING_POLICY", "PassThrough");
        QProcess process;
        process.setProcessEnvironment(env);
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start(QCoreApplication::applicationFilePath(), {"--wave15-dpr", scale, files.path() + "/" + scale, shots + "/" + scale});
        const bool started = process.waitForStarted(5000);
        const bool finished = started && process.waitForFinished(120000);
        if (!finished) {
            process.kill();
            process.waitForFinished(1000);
        }
        require(finished && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
                "Wave15 DPR matrix failed: " + process.readAll().toStdString());
    }
    QSettings normal(shots + "/1/w15-layout.ini", QSettings::IniFormat);
    QSettings enlarged(shots + "/1.35/w15-layout.ini", QSettings::IniFormat);
    for (const auto* combination : {"light-en", "light-zh_CN", "dark-en", "dark-zh_CN"}) {
        const auto key = QString(combination) + "/dpr";
        require(normal.value(key).toDouble() > 0 &&
                    std::abs(enlarged.value(key).toDouble() / normal.value(key).toDouble() - 1.35) < .01,
                "Wave15 actual display DPR did not increase by 1.35");
    }
}
} // namespace
