#pragma once
// A small subprocess-only matrix exercises real display scaling, independently
// of the main suite's useful 100/135% font-size matrix.
#include <QProcess>
#include <QProcessEnvironment>
#include <cmath>
namespace {
int diagnosticsDisplayMain(int& argc, char** argv) {
    const QString scale = QString::fromLocal8Bit(argv[2]);
    const QString root = QString::fromLocal8Bit(argv[3]);
    const QString evidence = QString::fromLocal8Bit(argv[4]);
    require((scale == "1" || scale == "1.35") && qEnvironmentVariable("QT_SCALE_FACTOR") == scale,
            "Display scale must be set before QApplication");
    require(QDir().mkpath(root + "/tmp") && QDir().mkpath(root + "/runtime") &&
                QDir().mkpath(root + "/config") && QDir().mkpath(evidence),
            "Cannot prepare isolated display-scale directories");
    require(QFile::setPermissions(root + "/runtime", QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                                       QFileDevice::ExeOwner), "Cannot isolate DPR runtime directory");
    qputenv("XDG_RUNTIME_DIR", (root + "/runtime").toUtf8());
    qputenv("HOME", root.toUtf8());
    qputenv("CFFIXED_USER_HOME", root.toUtf8());
    qputenv("XDG_CONFIG_HOME", (root + "/config").toUtf8());
    qputenv("XDG_DATA_HOME", (root + "/data").toUtf8());
    qputenv("XDG_CACHE_HOME", (root + "/cache").toUtf8());
    qputenv("XDG_STATE_HOME", (root + "/state").toUtf8());
    for (const auto* key : {"TMPDIR", "TMP", "TEMP"})
        qputenv(key, (root + "/tmp").toUtf8());
    QApplication app(argc, argv);
    app.setOrganizationName("NixHarborDisplayTests");
    app.setApplicationName("NixHarborDisplayTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root + "/dialog-state");
    QSettings report(evidence + "/display.ini", QSettings::IniFormat);
    for (const auto theme : {Appearance::Light, Appearance::Dark})
        for (const bool zh : {false, true}) {
            const auto combination = appearanceName(theme) + "-" + (zh ? "zh_CN" : "en");
            const auto preferences = root + "/config/" + combination + ".ini";
            {
                QSettings prefs(preferences, QSettings::IniFormat);
                prefs.setValue("language", zh ? "zh_CN" : "en");
                prefs.setValue("appearance", appearanceName(theme));
                prefs.setValue("region", 2);
                prefs.sync();
            }
            auto api = services(model());
            api.preferencesFile = preferences.toStdString();
            api.diagnostics = [](const Catalog&, const std::optional<MirrorCheck>&, const ProbeHistory&) { return "{}\n"; };
            StoreWindow w(api);
            w.resize(640, 760);
            w.show();
            until([&] { return shown<QPushButton>(w, "install_alacritty"); }, "DPR catalog did not load");
            quick(w, "settings");
            diagnosticsNoData(w, zh);
            auto* probeApp = diagnosticsControl<QComboBox>(w, "probe_app");
            probeApp->setCurrentIndex(probeApp->findData("gimp"));
            settle(10);
            quick(w, "probe");
            until([&] { return diagnosticsProbeIdle(w); }, "Diagnostics DPR probe: stop_probe missing or probe did not become idle");
            diagnosticsControl<QComboBox>(w, "probe_app")->setCurrentIndex(0);
            settle(10);
            diagnosticsControl<QComboBox>(w, "region")->setCurrentIndex(1);
            diagnosticsLatest(w, zh);
            auto* action = shown<QPushButton>(w, "export_diagnostics");
            require(action && action->isEnabled() && action->text() == (zh ? "导出诊断信息" : "Export diagnostics"),
                    "Display-scale export button is missing or unlocalized");
            diagnosticsViewport(w); // One lightweight Settings geometry pass; no full app geometry loop.
            const auto pixels = w.grab();
            const auto dpr = w.devicePixelRatioF();
            require(w.width() == 640 && w.height() == 760 && dpr > 0 &&
                        std::abs(pixels.devicePixelRatioF() - dpr) < .01 &&
                        std::abs(pixels.width() - w.width() * dpr) <= 1 &&
                        std::abs(pixels.height() - w.height() * dpr) <= 1,
                    "Actual display DPR does not match grabbed pixel dimensions");
            const auto filename = "w12-settings-diagnostics-display-" +
                                  QString(scale == "1" ? "100-" : "135-") + combination + ".png";
            require(pixels.save(evidence + "/" + filename), "Display-scale screenshot failed");
            report.beginGroup(combination);
            report.setValue("dpr", dpr);
            report.setValue("pixmapDpr", pixels.devicePixelRatioF());
            report.setValue("pixelWidth", pixels.width());
            report.setValue("pixelHeight", pixels.height());
            report.setValue("logicalWidth", w.width());
            report.setValue("logicalHeight", w.height());
            report.setValue("screenshot", filename);
            report.endGroup();
        }
    report.sync();
    require(report.status() == QSettings::NoError, "Cannot record actual display-scale evidence");
    return 0; // Never enter the main suite or recursively launch subprocesses.
}
void diagnosticsDisplayProcesses(const QString& tests, const QString& evidence) {
    QTemporaryDir fixtures(tests + "/w12-display-XXXXXX");
    QTemporaryDir captures(evidence + "/w12-display-XXXXXX");
    require(fixtures.isValid() && captures.isValid(), "Cannot isolate DPR subprocess output");
    captures.setAutoRemove(false); // Keep eight uniquely named screenshots and measured DPR reports.
    for (const QString scale : {QString("1"), QString("1.35")}) {
        auto env = QProcessEnvironment::systemEnvironment();
        // Inherited font/screen overrides must not mask the scale under test. Compare
        // measured relative DPR below, so a platform's native (e.g. Retina) ratio is valid.
        for (const auto* key : {"QT_SCREEN_SCALE_FACTORS", "QT_DEVICE_PIXEL_RATIO", "QT_FONT_DPI",
                                "QT_ENABLE_HIGHDPI_SCALING"})
            env.remove(key);
        env.insert("QT_QPA_PLATFORM", "offscreen");
        env.insert("QT_SCALE_FACTOR", scale);
        env.insert("QT_SCALE_FACTOR_ROUNDING_POLICY", "PassThrough");
        const auto root = fixtures.path() + "/" + scale;
        const auto shots = captures.path() + "/" + scale;
        env.insert("MYGIT_TESTS_DIR", root);
        env.insert("MYGIT_EVIDENCE_DIR", shots);
        QProcess process;
        process.setProcessEnvironment(env);
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start(QCoreApplication::applicationFilePath(), {"--diagnostics-dpr", scale, root, shots});
        const bool started = process.waitForStarted(5000);
        const bool finished = started && process.waitForFinished(30000);
        if (!finished) {
            process.kill();
            process.waitForFinished(1000);
        }
        require(finished && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
                "Focused diagnostics DPR subprocess failed: " + process.readAll().toStdString());
    }
    QSettings normal(captures.path() + "/1/display.ini", QSettings::IniFormat);
    QSettings scaled(captures.path() + "/1.35/display.ini", QSettings::IniFormat);
    for (const auto* combination : {"light-en", "light-zh_CN", "dark-en", "dark-zh_CN"}) {
        normal.beginGroup(combination);
        scaled.beginGroup(combination);
        const auto base = normal.value("dpr").toDouble();
        const auto enlarged = scaled.value("dpr").toDouble();
        require(base > 0 && std::abs(enlarged / base - 1.35) < .01 &&
                    normal.value("logicalWidth").toInt() == 640 && scaled.value("logicalWidth").toInt() == 640 &&
                    std::abs(scaled.value("pixelWidth").toDouble() / normal.value("pixelWidth").toDouble() - 1.35) < .01 &&
                    std::abs(scaled.value("pixelHeight").toDouble() / normal.value("pixelHeight").toDouble() - 1.35) < .01,
                "135% display scale did not change actual DPR and screenshot pixels relative to baseline");
        normal.endGroup();
        scaled.endGroup();
    }
    std::cout << "Diagnostics display DPR 100/135%: " << captures.path().toStdString() << '\n';
}
} // namespace
