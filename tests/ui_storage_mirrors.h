#pragma once
#include <atomic>
namespace {
struct StorageMirrorFixture {
    std::atomic_int measurements{}, clears{}, backups{}, probes{}, mode{};
    std::atomic_bool guiCallback{}, hold{};
    StorageUsage usage{123456789, 456, 789, 2345678901ULL, 345678901ULL};
    ProbeHistory exported;
};
Services storageMirrorServices(const std::shared_ptr<StorageMirrorFixture>& state, const QString& file) {
    auto api = services(model());
    api.preferencesFile = file.toStdString();
    api.storageUsage = [state] {
        ++state->measurements;
        state->guiCallback = state->guiCallback || QThread::currentThread() == qApp->thread();
        return state->usage;
    };
    api.clearDownloadCache = [state] {
        ++state->clears;
        state->guiCallback = state->guiCallback || QThread::currentThread() == qApp->thread();
        while (state->hold) QThread::msleep(2);
        state->usage.cacheBytes = 0;
        return CleanupResult{123456789, 2, 1};
    };
    api.removePreviousBackups = [state] {
        ++state->backups;
        state->guiCallback = state->guiCallback || QThread::currentThread() == qApp->thread();
        state->usage.previousBytes = 0;
        state->usage.previousClosureBytes = 0;
        return CleanupResult{456, 1, 0};
    };
    api.probe = [state](const Artifact& artifact, Region region, std::stop_token stop) {
        ++state->probes;
        require(region == Region::Auto, "Settings recommendation did not probe both regions");
        if (state->mode == 1) {
            while (!stop.stop_requested()) QThread::msleep(2);
            return std::vector<Probe>{};
        }
        if (state->mode == 2) throw std::runtime_error("private mirror failure");
        if (state->mode == 3)
            return std::vector<Probe>{{artifact.cn.front(), true, 18, .000123},
                                      {artifact.global.front(), true, 72, 1024}};
        return std::vector<Probe>{{artifact.cn.front() + "#measurement", true, 18, 8000000},
                                  {artifact.global.front() + "#measurement", true, 72, 2000000}};
    };
    api.diagnostics = [state](const Catalog&, const std::optional<MirrorCheck>&, const ProbeHistory& history) {
        state->exported = history;
        return "{}\n";
    };
    return api;
}
void storageMirrorViewport(StoreWindow& w, const char* name) {
    auto* widget = shown<QWidget>(w, name);
    require(widget, std::string("Missing Settings control: ") + name);
    auto* area = w.findChild<QScrollArea*>();
    require(area, "Settings has no scroll area");
    QPointer<QWidget> guarded(widget);
    QPointer<QScrollArea> guardedArea(area);
    QElapsedTimer elapsed;
    elapsed.start();
    bool contained = false;
    do {
        require(guarded && guardedArea, "Settings rebuilt while scrolling to its control");
        area->ensureWidgetVisible(widget, 0, 0);
        settle(20);
        contained = guarded && area->viewport()->rect().contains(QRect(widget->mapTo(area->viewport(), QPoint()), widget->size()));
    } while (!contained && elapsed.elapsed() < 1500);
    require(guarded && guardedArea && area->widget(), "Settings rebuilt while settling its scrolled viewport");
    require(area->widget()->width() <= area->viewport()->width(), "Storage/mirror horizontal overflow");
    require(contained, std::string("Storage/mirror control clipped in viewport: ") + name);
}
void storageMirrorMatrix(const QString& root, const QString& shots, const QString& scale) {
    QDir().mkpath(root);
    QDir().mkpath(shots);
    QSettings display(shots + "/storage-mirror-display-" + scale + ".ini", QSettings::IniFormat);
    for (const auto theme : {Appearance::Light, Appearance::Dark})
        for (const bool zh : {false, true})
            for (const int width : {640, 1120}) {
                const auto suffix = appearanceName(theme) + "-" + (zh ? "zh_CN" : "en") + "-" +
                                    (scale == "1" ? "100" : "135") + "-" + QString::number(width);
                const auto file = root + "/" + suffix + ".ini";
                {
                    QSettings prefs(file, QSettings::IniFormat);
                    prefs.clear();
                    prefs.setValue("language", zh ? "zh_CN" : "en");
                    prefs.setValue("appearance", appearanceName(theme));
                    prefs.setValue("region", 2);
                    prefs.sync();
                }
                auto state = std::make_shared<StorageMirrorFixture>();
                auto api = storageMirrorServices(state, file);
                {
                    StoreWindow w(api);
                    w.resize(width, 850);
                    w.show();
                    until([&] { return shown<QPushButton>(w, "install_alacritty"); }, "Storage/mirror catalog failed");
                    quick(w, "settings");
                    until([&] { const auto* control = shown<QPushButton>(w, "clear_cache"); return control && control->isEnabled(); }, "Storage measurement failed");
                    require(diagnosticsControl<QLabel>(w, "storage_cache")->text().contains("123,456,789") &&
                                diagnosticsControl<QLabel>(w, "storage_active")->text().contains("2,345,678,901") &&
                                diagnosticsControl<QLabel>(w, "storage_previous")->text().contains("345,678,901"),
                            "Storage values lost exact bytes or used local records as app sizes");
                    const auto calls = state->measurements.load();
                    settle(550);
                    require(state->measurements == calls, "Storage queries run on the task poll timer");
                    geometry(w, false);
                    const auto pixmap = w.grab();
                    require(w.width() == width && std::abs(pixmap.width() - width * w.devicePixelRatioF()) <= 1 &&
                                std::abs(pixmap.devicePixelRatioF() - w.devicePixelRatioF()) < .01,
                            "Storage/mirror screenshot does not reflect real display scale");
                    display.setValue(suffix + "/dpr", w.devicePixelRatioF());
                    display.setValue(suffix + "/pixels", pixmap.width());
                    for (const auto* name : {"storage_cache", "storage_active", "storage_previous", "clear_cache", "remove_backups"})
                        storageMirrorViewport(w, name);
                    shot(w, shots + "/storage-mirror-" + suffix + "-storage.png");
                    quick(w, "remove_backups");
                    auto* consent = diagnosticsControl<QMessageBox>(w, "remove_backups_confirmation");
                    require(consent && consent->defaultButton() == consent->button(QMessageBox::Cancel) &&
                                consent->escapeButton() == consent->button(QMessageBox::Cancel), "Backup cleanup has unsafe default");
                    geometry(*consent, false);
                    shot(*consent, shots + "/storage-mirror-" + suffix + "-backup-dialog.png");
                    consent->button(QMessageBox::Cancel)->click();
                    settle(20);
                    require(state->backups == 0, "Rejected backup cleanup ran");
                    storageMirrorViewport(w, "probe");
                    quick(w, "probe");
                    until([&] { return diagnosticsProbeIdle(w); }, "Recommendation probe did not finish");
                    require(diagnosticsControl<QComboBox>(w, "region")->currentIndex() == 2, "Probe silently changed manual selection");
                    const auto result = diagnosticsControl<QLabel>(w, "probe_results")->text();
                    require(result.contains("18") && result.contains("72") && result.contains("8.00") && result.contains("2.00") &&
                                result.contains(zh ? "中国大陆" : "Mainland China") && result.contains(zh ? "全球" : "Global"),
                            "Regional latency/throughput measurements are missing");
                    for (const auto* name : {"probe", "stop_probe", "probe_results", "recommendation_summary", "apply_recommendation"})
                        storageMirrorViewport(w, name);
                    geometry(w, false);
                    shot(w, shots + "/storage-mirror-" + suffix + "-mirrors.png");
                    quick(w, "apply_recommendation");
                    auto* apply = diagnosticsControl<QMessageBox>(w, "apply_recommendation_confirmation");
                    require(apply && apply->defaultButton() == apply->button(QMessageBox::Cancel) &&
                                apply->escapeButton() == apply->button(QMessageBox::Cancel), "Manual region replacement lacks safe consent");
                    geometry(*apply, false);
                    shot(*apply, shots + "/storage-mirror-" + suffix + "-apply-dialog.png");
                    apply->button(QMessageBox::Cancel)->click();
                    settle(20);
                    require(diagnosticsControl<QComboBox>(w, "region")->currentIndex() == 2, "Rejected recommendation changed region");
                    quick(w, "apply_recommendation");
                    diagnosticsControl<QMessageBox>(w, "apply_recommendation_confirmation")->button(QMessageBox::Yes)->click();
                    settle(30);
                    require(diagnosticsControl<QComboBox>(w, "region")->currentIndex() == 1, "Accepted recommendation not applied");
                    require(diagnosticsControl<QLabel>(w, "probe_results")->text() == result, "Settings rebuild lost measured results");
                    quick(w, "remove_backups");
                    diagnosticsControl<QMessageBox>(w, "remove_backups_confirmation")->button(QMessageBox::Yes)->click();
                    until([&] { const auto* control = shown<QPushButton>(w, "clear_cache"); return state->backups == 1 && control && control->isEnabled(); }, "Backup cleanup did not complete");
                    require(diagnosticsControl<QLabel>(w, "storage_previous")->text().contains("0"), "Backup usage not refreshed after cleanup");
                    state->hold = true;
                    quick(w, "clear_cache");
                    until([&] { return state->clears == 1; }, "Cache cleanup did not start");
                    bool responsive = false;
                    QTimer::singleShot(0, &w, [&] { responsive = true; state->hold = false; });
                    until([&] { const auto* control = shown<QPushButton>(w, "clear_cache"); return responsive && control && control->isEnabled(); }, "Cleanup blocked UI");
                    require(diagnosticsControl<QLabel>(w, "storage_cache")->text().contains("0") && !state->guiCallback,
                            "Cache cleanup failed to refresh or ran on GUI thread");
                    geometry(w, false);
                    storageMirrorViewport(w, "storage_result");
                    state->mode = 3;
                    quick(w, "probe");
                    until([&] { return diagnosticsProbeIdle(w); }, "Small-throughput probe did not finish");
                    const auto tinyRates = diagnosticsControl<QLabel>(w, "probe_results")->text();
                    require(tinyRates.contains(zh ? "0.000123 字节/秒" : "0.000123 B/s") &&
                                tinyRates.contains(zh ? "1.02 kB/秒" : "1.02 kB/s") && !tinyRates.contains("0.00 MB"),
                            "Small positive transfer rates were rounded to zero");
                    state->mode = 0;
                    quick(w, "probe");
                    until([&] { return diagnosticsProbeIdle(w); }, "Baseline recommendation restore failed");
                    state->mode = 1;
                    quick(w, "probe");
                    const auto completed = QSettings(file, QSettings::IniFormat).value("mirror/completedAt");
                    quick(w, "stop_probe");
                    until([&] { return diagnosticsProbeIdle(w); }, "Probe cancellation failed");
                    require(QSettings(file, QSettings::IniFormat).value("mirror/completedAt") == completed,
                            "Cancelled probe replaced completed history");
                }
                {
                    StoreWindow reopened(api);
                    reopened.show();
                    until([&] { return shown<QPushButton>(reopened, "install_alacritty"); }, "Restart catalog failed");
                    quick(reopened, "settings");
                    require(diagnosticsControl<QLabel>(reopened, "recommendation_summary")->text().contains(zh ? "推荐地区：中国大陆" : "Recommended: Mainland China") &&
                                diagnosticsControl<QComboBox>(reopened, "region")->currentIndex() == 1,
                            "Recommendation/history or applied region lost after restart");
                    state->mode = 2;
                    quick(reopened, "probe");
                    until([&] { return diagnosticsProbeIdle(reopened); }, "Failed probe did not complete");
                    require(QSettings(file, QSettings::IniFormat).value("mirror/completedAt").toLongLong() > 0 &&
                                QSettings(file, QSettings::IniFormat).value("mirror/recommended").toInt() == -1,
                            "Failed-completed probe did not persist a no-recommendation history");
                    require(!diagnosticsControl<QPushButton>(reopened, "apply_recommendation")->isEnabled(), "Failed probe retained stale Apply action");
                    const auto destination = root + "/history-" + suffix + ".json";
                    if (QFileInfo::exists(destination))
                        require(QFile::remove(destination), "Cannot reset owned diagnostics fixture");
                    diagnosticsExport(reopened, destination, zh);
                    require(state->exported.completedAt > 0 && !state->exported.recommended,
                            "Diagnostics callback did not receive completed failure history");
                }
                {
                    StoreWindow failedRestart(api);
                    failedRestart.show();
                    until([&] { return shown<QPushButton>(failedRestart, "install_alacritty"); }, "Failed-history restart catalog not ready");
                    quick(failedRestart, "settings");
                    require(diagnosticsControl<QLabel>(failedRestart, "recommendation_summary")->text().contains(zh ? "暂无推荐" : "No recommendation"),
                            "No-recommendation completion lost on restart");
                }
            }
}
int storageMirrorDisplayMain(int& argc, char** argv) {
    const auto scale = QString::fromLocal8Bit(argv[2]);
    const auto root = QString::fromLocal8Bit(argv[3]);
    const auto evidence = QString::fromLocal8Bit(argv[4]);
    require(qEnvironmentVariable("QT_SCALE_FACTOR") == scale, "Storage/mirror scale set too late");
    QDir().mkpath(root + "/runtime");
    QDir().mkpath(root + "/tmp");
    QFile::setPermissions(root + "/runtime", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    qputenv("HOME", root.toUtf8());
    qputenv("CFFIXED_USER_HOME", root.toUtf8());
    qputenv("XDG_RUNTIME_DIR", (root + "/runtime").toUtf8());
    qputenv("XDG_CONFIG_HOME", (root + "/config").toUtf8());
    qputenv("XDG_DATA_HOME", (root + "/data").toUtf8());
    qputenv("XDG_CACHE_HOME", (root + "/cache").toUtf8());
    qputenv("TMPDIR", (root + "/tmp").toUtf8());
    QApplication app(argc, argv);
    app.setOrganizationName("NixHarborStorageMirrorTests");
    app.setApplicationName("NixHarborStorageMirrorTests");
    storageMirrorMatrix(root, evidence, scale);
    return 0;
}
void storageMirrorDisplayProcesses(const QString& tests, const QString& evidence) {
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
        process.start(QCoreApplication::applicationFilePath(),
                      {"--storage-mirror-dpr", scale, tests + "/storage-mirror-" + scale, evidence});
        const bool finished = process.waitForStarted(5000) && process.waitForFinished(60000);
        if (!finished) { process.kill(); process.waitForFinished(1000); }
        require(finished && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
                "Storage/mirror DPR matrix failed: " + process.readAll().toStdString());
    }
    QSettings normal(evidence + "/storage-mirror-display-1.ini", QSettings::IniFormat);
    QSettings scaled(evidence + "/storage-mirror-display-1.35.ini", QSettings::IniFormat);
    for (const auto theme : {QString("light"), QString("dark")})
        for (const auto language : {QString("en"), QString("zh_CN")})
            for (const auto width : {640, 1120}) {
                const auto base = theme + "-" + language;
                const auto key = QString::number(width) + "/dpr";
                const auto ratio = scaled.value(base + "-135-" + key).toDouble() /
                                   normal.value(base + "-100-" + key).toDouble();
                require(std::isfinite(ratio) && std::abs(ratio - 1.35) < .01, "Storage/mirror DPR matrix did not apply 135% scaling");
            }
    std::cout << "Storage/mirror 16-case display matrix and actions passed\n";
}
} // namespace
