#pragma once
// Included by test_ui.cpp: exercises the real Settings button and local file dialog.
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QPointer>
#include <QScrollBar>
#include <QTemporaryDir>
#include <condition_variable>
#include <atomic>
#include <chrono>
namespace {
bool diagnosticsStatusContains(StoreWindow& w, const QString& text) {
    const auto* status = shown<QLabel>(w, "catalog_status");
    return status && status->text().contains(text);
}
bool diagnosticsProbeIdle(StoreWindow& w) {
    const auto* stop = shown<QPushButton>(w, "stop_probe");
    return stop && !stop->isEnabled();
}
template <typename T>
T* diagnosticsControl(StoreWindow& w, const char* name) {
    T* control = nullptr;
    const std::string message = std::string("Diagnostics control did not become available: ") + name;
    until([&] {
        control = shown<T>(w, name);
        return control != nullptr;
    }, message.c_str());
    return control;
}
struct DiagnosticsState {
    Catalog catalog;
    std::optional<MirrorCheck> check;
    std::atomic_int exports{};
    bool throwExport{};
    std::atomic_bool callbackOnGui{};
    std::function<void()> beforeWrite;
    std::atomic_bool holdProbe{true}, holdCatalog{}, catalogEntered{};
    std::atomic_int probeMode{};
    const QByteArray bytes = QString::fromUtf8("{\n  \"portable\": true, \"note\": \"诊断信息\"\n}\n").toUtf8();
};
QByteArray diagnosticsBytes(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "Cannot read selected diagnostics file");
    return file.readAll();
}
void diagnosticsFixture(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(),
            "Cannot prepare diagnostics destination fixture");
}
void diagnosticsInViewport(StoreWindow& w, QWidget* control) {
    require(control && control->isVisibleTo(&w), "Diagnostics control hidden");
    QScrollArea* area = nullptr;
    for (auto* parent = control->parentWidget(); parent; parent = parent->parentWidget())
        if ((area = qobject_cast<QScrollArea*>(parent)))
            break;
    require(area && area->widget(), "Diagnostics is outside the Settings scroll area");
    QPointer<QWidget> guardedControl(control);
    QPointer<QScrollArea> guardedArea(area);
    QElapsedTimer elapsed;
    elapsed.start();
    bool contained = false;
    do {
        require(guardedControl && guardedArea && area->widget(),
                "Diagnostics Settings rebuilt while checking the scrolled viewport");
        area->ensureWidgetVisible(control, 0, 12);
        settle(20);
        contained = guardedControl && guardedArea && area->viewport()->rect().contains(
            QRect(control->mapTo(area->viewport(), QPoint()), control->size()));
    } while (!contained && elapsed.elapsed() < 1500);
    require(guardedControl && guardedArea && area->widget(),
            "Diagnostics Settings rebuilt while settling its scrolled viewport");
    require(contained, "Diagnostics control is clipped in the actual scrolled viewport: " +
                        geometryDescription(*control) + " viewport=" + geometryDescription(*area->viewport()));
    require(area->widget()->width() <= area->viewport()->width(), "Diagnostics causes horizontal overflow");
}
QFileDialog* diagnosticsChooser(StoreWindow& w, const QString& destination, bool zh) {
    auto* action = diagnosticsControl<QPushButton>(w, "export_diagnostics");
    diagnosticsInViewport(w, action);
    action = diagnosticsControl<QPushButton>(w, "export_diagnostics");
    action->click();
    settle(30);
    auto* dialog = shown<QFileDialog>(w, "diagnostics_destination");
    require(dialog && dialog->acceptMode() == QFileDialog::AcceptSave &&
                dialog->testOption(QFileDialog::DontUseNativeDialog) &&
                dialog->supportedSchemes() == QStringList{"file"},
            "Export did not offer a portable local save dialog");
    require(dialog->windowTitle() == (zh ? "导出诊断信息" : "Export diagnostics") &&
                dialog->labelText(QFileDialog::Accept) == (zh ? "保存" : "Save") &&
                dialog->labelText(QFileDialog::Reject) == (zh ? "取消" : "Cancel"),
            "Diagnostics destination UI is not localized");
    dialog->setDirectory(QFileInfo(destination).absolutePath());
    // selectFile(absolutePath) can retain the default filename in a shown Qt dialog.
    auto* name = dialog->findChild<QLineEdit*>("fileNameEdit");
    require(name, "Qt save dialog filename editor missing");
    name->setText(QFileInfo(destination).fileName());
    settle(20);
    require(dialog->selectedFiles() == QStringList{destination}, "Dialog did not select the requested file");
    return dialog;
}
void diagnosticsAccept(QFileDialog* dialog) {
    // Use the actual dialog's Save action, including QFileDialog's path validation.
    auto* buttons = dialog->findChild<QDialogButtonBox*>();
    require(buttons && buttons->button(QDialogButtonBox::Save), "Save action missing in destination dialog");
    buttons->button(QDialogButtonBox::Save)->click();
    settle(30);
}
void diagnosticsResult(StoreWindow& w, bool success, bool zh) {
    auto* result = diagnosticsControl<QMessageBox>(w, "diagnostics_result");
    require(result->text() ==
                (success ? (zh ? "诊断信息已保存。" : "Diagnostics saved.")
                         : (zh ? "无法保存诊断信息。请选择可写的本地文件后重试。"
                               : "Could not save diagnostics. Choose a writable local file and try again.")),
            "Diagnostics result text is not localized");
    require(result->detailedText().isEmpty() && result->informativeText().isEmpty() &&
                result->button(QMessageBox::Ok) &&
                result->button(QMessageBox::Ok)->text() == (zh ? "确定" : "OK"),
            "Diagnostics result exposes technical details or an unlocalized button");
    for (auto* widget : result->findChildren<QWidget*>())
        require(!widget->toolTip().contains("secret") &&
                    (!qobject_cast<QLabel*>(widget) || !qobject_cast<QLabel*>(widget)->text().contains("secret")),
                "Diagnostics exception leaked to visible text or tooltip");
    result->button(QMessageBox::Ok)->click();
    settle(30);
}
void diagnosticsReplace(StoreWindow& w, bool accept, bool zh) {
    auto* box = shown<QMessageBox>(w, "diagnostics_replace");
    require(box && box->defaultButton() == box->button(QMessageBox::Cancel) &&
                box->escapeButton() == box->button(QMessageBox::Cancel),
            "Replacing diagnostics lacks explicit consent with a safe default");
    require(box->button(QMessageBox::Save) && box->button(QMessageBox::Cancel) &&
                box->text() == (zh ? "要用诊断信息替换所选文件吗？" : "Replace the selected file with diagnostics?") &&
                box->button(QMessageBox::Save)->text() == (zh ? "替换" : "Replace") &&
                box->button(QMessageBox::Cancel)->text() == (zh ? "取消" : "Cancel"),
            "Replacement consent is not localized");
    box->button(accept ? QMessageBox::Save : QMessageBox::Cancel)->click();
    settle(30);
}
void diagnosticsExport(StoreWindow& w, const QString& path, bool zh, bool replace = false) {
    diagnosticsAccept(diagnosticsChooser(w, path, zh));
    if (replace)
        diagnosticsReplace(w, true, zh);
    diagnosticsResult(w, true, zh);
}
void diagnosticsNoData(StoreWindow& w, bool zh) {
    auto* summary = shown<QLabel>(w, "mirror_summary");
    require(summary && summary->text() ==
                (zh ? "先检测连接，即可在报告中看到镜像数据。"
                    : "Run a connection check to include mirror data in the report."),
            "Settings does not explain that no check has ever completed");
}
void diagnosticsLatest(StoreWindow& w, bool zh) {
    auto* summary = shown<QLabel>(w, "mirror_summary");
    require(summary && summary->text() ==
                (zh ? "上次检测 · gimp · 全球\n镜像：1/2 可连接 · 最低延迟：42 毫秒"
                    : "Last completed check · gimp · Global\nMirrors: 1/2 reachable · Best latency: 42 ms"),
            "Last completed summary differs from the actual measured app/region/data or current language");
}
void diagnosticsViewport(StoreWindow& w) {
    geometry(w, false);
    diagnosticsInViewport(w, shown<QPushButton>(w, "export_diagnostics"));
    auto* summary = shown<QLabel>(w, "mirror_summary");
    auto* area = w.findChild<QScrollArea*>();
    require(summary && area && area->verticalScrollBar()->value() > 0 &&
                area->viewport()->rect().contains(QRect(summary->mapTo(area->viewport(), QPoint()), summary->size())),
            "Mirror summary/export were not tested inside the actual scrolled viewport");
}
// A bounded condition variable is only a failure escape hatch. The event loop releases
// the worker normally; no long sleep is used to infer responsiveness.
void diagnosticsResponsive(StoreWindow& w, const std::shared_ptr<DiagnosticsState>& state,
                           const std::shared_ptr<Model>& m, const QString& path, bool zh) {
    struct Gate {
        std::mutex mutex;
        std::condition_variable changed;
        bool released{};
        std::atomic_bool entered{}, timedOut{};
        void release() {
            std::lock_guard lock(mutex);
            released = true;
            changed.notify_all();
        }
    };
    auto gate = std::make_shared<Gate>();
    struct ReleaseOnExit {
        std::shared_ptr<Gate> gate;
        ~ReleaseOnExit() { gate->release(); }
    } cleanup{gate};
    const auto exports = state->exports.load();
    state->beforeWrite = [gate] {
        std::unique_lock lock(gate->mutex);
        gate->entered = true;
        gate->timedOut = !gate->changed.wait_for(lock, std::chrono::seconds(2), [&] { return gate->released; });
    };
    diagnosticsAccept(diagnosticsChooser(w, path, zh));
    diagnosticsReplace(w, true, zh);
    until([&] { return gate->entered.load(); }, "Diagnostics callback did not enter");
    require(!state->callbackOnGui && !gate->timedOut, "Diagnostics callback blocked the Qt GUI thread");
    quick(w, "discover");
    quick(w, "settings");
    diagnosticsControl<QComboBox>(w, "language")->setCurrentIndex(zh ? 0 : 1);
    settle(20);
    auto* action = shown<QPushButton>(w, "export_diagnostics");
    require(action && !action->isEnabled(), "Pending export became available after rebuilding Settings");
    action->click();
    require(!shown<QFileDialog>(w, "diagnostics_destination") && state->exports == exports + 1,
            "Pending export opened a duplicate chooser or serializer");
    // Change both source values while the callback is stalled. It must still receive
    // the verified edition 8 / VLC China snapshots taken when Save was accepted.
    auto* probeApp = diagnosticsControl<QComboBox>(w, "probe_app");
    probeApp->setCurrentIndex(probeApp->findData("gimp"));
    settle(20);
    diagnosticsControl<QComboBox>(w, "region")->setCurrentIndex(2);
    state->probeMode = 0;
    quick(w, "probe");
    until([&] { return diagnosticsProbeIdle(w); }, "Diagnostics responsive export: stop_probe missing or probe did not become idle");
    diagnosticsLatest(w, !zh);
    {
        std::lock_guard lock(m->mutex);
        m->catalog.version = 9;
    }
    quick(w, "reload_catalog");
    until([&] { return diagnosticsStatusContains(w, "9"); },
          "Diagnostics responsive export: catalog_status missing or verified catalog 9 did not appear");
    auto tick = std::make_shared<std::atomic_bool>(false);
    QTimer::singleShot(0, &w, [gate, tick] { *tick = true; gate->release(); });
    until([&] { return tick->load(); }, "Qt event loop did not release diagnostics");
    diagnosticsResult(w, true, !zh); // Completion uses the new view's current language.
    require(!gate->timedOut && state->exports == exports + 1 && state->catalog.version == 8 &&
                state->check && state->check->appId == "vlc" && state->check->region == Region::China &&
                state->check->results.size() == 1 && !state->check->results[0].reachable &&
                diagnosticsBytes(path) == state->bytes && diagnosticsControl<QPushButton>(w, "export_diagnostics")->isEnabled(),
            "Pending export lost its value snapshots, bytes or completion state");
    state->beforeWrite = {};
    diagnosticsControl<QComboBox>(w, "language")->setCurrentIndex(zh ? 1 : 0);
    settle(20);
    diagnosticsLatest(w, zh);
}
void diagnosticsMatrix(bool zh, const QString& preferences, const QString& screenshot, bool edges) {
    QTemporaryDir fixture(QFileInfo(preferences).absolutePath() + "/w12-diagnostics-XXXXXX");
    require(fixture.isValid(), "Cannot isolate diagnostics fixtures");
    const auto dir = fixture.path() + "/files";
    require(QDir().mkpath(dir), "Cannot create diagnostics destinations");
    const auto localPreferences = fixture.path() + "/preferences.ini";
    {
        QSettings source(preferences, QSettings::IniFormat), target(localPreferences, QSettings::IniFormat);
        for (const auto* key : {"language", "region", "appearance"})
            target.setValue(key, source.value(key));
        target.sync();
    }
    // Only QFileDialog uses default-format preferences. Restore the main suite's format on exit.
    struct DefaultFormat {
        QSettings::Format previous = QSettings::defaultFormat();
        ~DefaultFormat() { QSettings::setDefaultFormat(previous); }
    } format;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, fixture.path() + "/dialog-state");
    auto m = model();
    auto state = std::make_shared<DiagnosticsState>();
    auto api = services(m);
    api.preferencesFile = localPreferences.toStdString();
    api.catalog = [m, state] {
        state->catalogEntered = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (state->holdCatalog && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        std::lock_guard lock(m->mutex);
        if (m->failCatalog)
            throw std::runtime_error("secret catalog source rejected");
        return m->catalog;
    };
    api.probe = [state](const Artifact& a, Region, std::stop_token stop) {
        while (state->holdProbe && !stop.stop_requested())
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        if (state->probeMode == 1)
            throw std::runtime_error("secret probe failure");
        if (state->probeMode == 2)
            return std::vector<Probe>{};
        if (state->probeMode == 3)
            return std::vector<Probe>{{a.global.front(), false, 0, 0}};
        return std::vector<Probe>{{a.global.front(), true, 42, 2000000}, {a.cn.front(), false, 0, 0}};
    };
    api.diagnostics = [state](const Catalog& catalog, const std::optional<MirrorCheck>& check, const ProbeHistory&) {
        ++state->exports;
        state->callbackOnGui = QThread::currentThread() == qApp->thread();
        if (state->throwExport)
            throw std::runtime_error("secret token=do-not-display /private/user-path");
        if (state->beforeWrite)
            state->beforeWrite();
        state->catalog = catalog;
        state->check = check;
        return std::string(state->bytes.constData(), state->bytes.size());
    };
    const auto path = dir + "/chosen-诊断.json";
    const auto existing = dir + "/keep.json";
    const QByteArray original("existing destination\n");
    diagnosticsFixture(existing, original);
    StoreWindow w(api);
    w.resize(640, 760);
    w.show();
    until([&] { return shown<QPushButton>(w, "install_alacritty"); }, "Diagnostics catalog not ready");
    click(w, "settings");
    require(diagnosticsControl<QPushButton>(w, "export_diagnostics")->text() ==
                (zh ? "导出诊断信息" : "Export diagnostics"), "Export button text differs from the specification");
    diagnosticsNoData(w, zh);
    require(diagnosticsStatusContains(w, zh ? "已验证目录" : "Verified collection"),
            "Diagnostics Settings omits the verified catalog summary");
    if (edges) {
        auto* chooser = diagnosticsChooser(w, existing, zh);
        chooser->reject();
        settle(30);
        require(state->exports == 0 && diagnosticsBytes(existing) == original &&
                    !shown<QMessageBox>(w, "diagnostics_result"), "Cancelling export changed a destination or showed a result");
        diagnosticsAccept(diagnosticsChooser(w, existing, zh));
        diagnosticsReplace(w, false, zh);
        require(state->exports == 0 && diagnosticsBytes(existing) == original, "Refusing replacement wrote diagnostics");
        diagnosticsExport(w, path, zh);
        require(state->exports == 1 && !state->check && state->catalog.version == 8 &&
                    diagnosticsBytes(path) == state->bytes, "Export did not write the callback's exact UTF-8 bytes");
    }

    auto* probeApp = diagnosticsControl<QComboBox>(w, "probe_app");
    probeApp->setCurrentIndex(probeApp->findData("gimp"));
    settle(30);
    diagnosticsControl<QComboBox>(w, "region")->setCurrentIndex(2);
    click(w, "probe");
    click(w, "discover");
    click(w, "settings");
    diagnosticsControl<QComboBox>(w, "region")->setCurrentIndex(1);
    diagnosticsNoData(w, zh);
    require(diagnosticsControl<QPushButton>(w, "stop_probe")->isEnabled() &&
                !diagnosticsControl<QPushButton>(w, "probe")->isEnabled(), "Navigated view lost pending probe state");
    state->holdProbe = false;
    until([&] { return diagnosticsProbeIdle(w); }, "Diagnostics navigation: stop_probe missing or probe did not become idle");
    diagnosticsLatest(w, zh); // New view, China selected; actual check completed for Global.
    require(diagnosticsControl<QPushButton>(w, "probe")->isEnabled(), "Completion did not enable the new view's probe action");
    diagnosticsControl<QComboBox>(w, "language")->setCurrentIndex(zh ? 0 : 1);
    settle(20);
    diagnosticsLatest(w, !zh);
    diagnosticsControl<QComboBox>(w, "language")->setCurrentIndex(zh ? 1 : 0);
    settle(20);
    diagnosticsLatest(w, zh);
    diagnosticsViewport(w);
    shot(w, screenshot); // Keep all eight existing theme/language/font captures.
    if (!edges)
        return; // Other combinations cover visible geometry without repeating failing dialogs.
    const auto verifyLatestExport = [&](const QString& destination) {
        diagnosticsExport(w, destination, zh, QFileInfo::exists(destination));
        require(state->check && state->check->appId == "gimp" && state->check->region == Region::Global &&
                    state->check->results.size() == 2 && state->check->results[0].reachable &&
                    state->check->results[0].milliseconds == 42 && state->check->results[0].bytesPerSecond == 2000000 &&
                    state->check->results[0].url == m->catalog.apps[3].artifacts[0].global.front() &&
                    state->check->results[1].url == m->catalog.apps[3].artifacts[0].cn.front() &&
                    !state->check->results[1].reachable && state->check->results[1].milliseconds == 0 &&
                    state->check->results[1].bytesPerSecond == 0 && diagnosticsBytes(destination) == state->bytes,
                "Export differs from the last completed app/region/probes or callback bytes");
    };
    verifyLatestExport(path);
    diagnosticsControl<QComboBox>(w, "probe_app")->setCurrentIndex(0);
    settle(30);
    diagnosticsLatest(w, zh);
    verifyLatestExport(existing);

    // Cancellation preserves the completed check; a completed failure records no recommendation.
    state->holdProbe = true;
    click(w, "probe");
    click(w, "stop_probe");
    until([&] { return diagnosticsProbeIdle(w); }, "Diagnostics cancelled probe: stop_probe missing or probe did not become idle");
    diagnosticsLatest(w, zh);
    verifyLatestExport(path); // A cancelled refresh must retain all context and bytes.
    state->holdProbe = false;
    state->probeMode = 1;
    click(w, "probe");
    until([&] { return diagnosticsProbeIdle(w); }, "Diagnostics failed probe: stop_probe missing or probe did not become idle");
    diagnosticsNoData(w, zh);
    diagnosticsExport(w, path, zh, true);
    require(!state->check && !diagnosticsControl<QPushButton>(w, "apply_recommendation")->isEnabled(),
            "Failed completed probe retained stale measurements or recommendation");
    state->probeMode = 2;
    click(w, "probe");
    until([&] { return diagnosticsProbeIdle(w); }, "Diagnostics empty probe: stop_probe missing or probe did not become idle");
    require(diagnosticsControl<QLabel>(w, "mirror_summary")->text().contains(zh ? "0/0 可连接" : "0/0 reachable") &&
                diagnosticsControl<QLabel>(w, "mirror_summary")->text().contains(zh ? "暂无数据" : "No data"),
            "Completed empty check is not distinguished from an unchecked selection");
    state->probeMode = 3;
    click(w, "probe");
    until([&] { return diagnosticsProbeIdle(w); }, "Diagnostics unreachable probe: stop_probe missing or probe did not become idle");
    require(diagnosticsControl<QLabel>(w, "mirror_summary")->text().contains(zh ? "0/1 可连接" : "0/1 reachable"),
            "All-unreachable summary count wrong");
    diagnosticsExport(w, path, zh, true);
    require(state->check && state->check->appId == "vlc" && state->check->results.size() == 1 &&
                !state->check->results[0].reachable, "Export did not advance to the most recent completed check");

    diagnosticsResponsive(w, state, m, path, zh);
    diagnosticsFixture(existing, original);
    state->throwExport = true;
    diagnosticsAccept(diagnosticsChooser(w, existing, zh));
    diagnosticsReplace(w, true, zh);
    diagnosticsResult(w, false, zh);
    require(diagnosticsBytes(existing) == original, "Serializer error destroyed an existing destination");
    state->throwExport = false;
    const auto filesBeforeFailure = QDir(dir).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
    const auto blocked = dir + "/blocked.json";
    QDir().rmdir(blocked); // Only the empty directory owned by this repeatable test.
    require(!QFileInfo::exists(blocked), "Write-failure fixture is not empty");
    // A directory appearing after selection deterministically exercises QSaveFile's open failure.
    state->beforeWrite = [blocked] { require(QDir().mkpath(blocked), "Cannot prepare write failure"); };
    diagnosticsAccept(diagnosticsChooser(w, blocked, zh));
    diagnosticsResult(w, false, zh);
    state->beforeWrite = {};
    require(QFileInfo(blocked).isDir() && diagnosticsBytes(existing) == original,
            "Write failure fixture was not exercised or changed an existing destination");
    require(QDir(dir).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot) ==
                filesBeforeFailure, "Failed export left a temporary file");

    // Reload retains the old UI catalog, but diagnostics must receive an unverified empty catalog.
    state->holdCatalog = true;
    state->catalogEntered = false;
    click(w, "reload_catalog");
    until([&] { return state->catalogEntered.load(); }, "Catalog reload did not start");
    diagnosticsExport(w, path, zh, true);
    require(state->catalog.version == 0 && state->catalog.apps.empty() && state->check->appId == "gimp",
            "Loading catalog exported stale verified metadata or lost the latest probe");
    {
        std::lock_guard lock(m->mutex);
        m->failCatalog = true;
    }
    state->holdCatalog = false;
    until([&] { return diagnosticsStatusContains(w, zh ? "暂不可用" : "unavailable"); },
          "Diagnostics failed reload: catalog_status missing or unavailable status did not appear");
    diagnosticsExport(w, path, zh, true);
    require(state->catalog.version == 0 && state->catalog.apps.empty(), "Failed catalog exported stale verified metadata");
}
} // namespace
