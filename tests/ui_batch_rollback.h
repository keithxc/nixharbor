#pragma once
// Wave11 My Apps checks: Update All banner, sequential batch behavior and rollback.
// Included by test_ui.cpp after its helpers; uses the real signed catalog.
#include "ui_catalog_matrix.h"
#include <QMessageBox>
#include <algorithm>
#include <memory>
#include <mutex>
namespace {
struct RestoreCall {
    std::string id, expected;

};
struct Wave11Model {
    std::mutex mutex;
    Catalog catalog;
    std::map<std::string, std::string> installed, previous;
    std::map<std::string, Task> tasks;
    std::vector<std::string> stale, installOrder, cancelled;
    std::vector<RestoreCall> restores;
    int failCall{-1};
    bool overlap{};
};
const App& catalogApp(const Catalog& c, const std::string& id) {
    for (const auto& app : c.apps)
        if (app.appId == id)
            return app;
    throw std::runtime_error("Catalog app missing: " + id);
}
constexpr const char* kGimpPrevious = "2.10.38";
// Three outdated open-source apps, an up-to-date proprietary app and one restorable app.
std::shared_ptr<Wave11Model> wave11Model(const Catalog& c) {
    auto m = std::make_shared<Wave11Model>();
    m->catalog = c;
    for (const auto& app : c.apps)
        if (app.appId == "gimp") {
            m->installed[app.appId] = app.version;
            m->previous[app.appId] = kGimpPrevious;
        } else if (app.appId == "wechat")
            m->installed[app.appId] = app.version;
        else if (!app.requiresConsent && m->stale.size() < 3) {
            m->installed[app.appId] = "0.9.0";
            m->stale.push_back(app.appId);
        }
    return m;
}
Services wave11Services(const std::shared_ptr<Wave11Model>& m, const QString& prefs) {
    Services s;
    s.catalog = [m] {
        std::lock_guard l(m->mutex);
        return m->catalog;
    };
    s.installed = [m] {
        std::lock_guard l(m->mutex);
        return m->installed;
    };
    s.tasks = [m] {
        std::lock_guard l(m->mutex);
        return m->tasks;
    };
    s.install = [m](const App& app, Region) {
        std::lock_guard l(m->mutex);
        for (const auto& [id, task] : m->tasks)
            if (id != app.appId && task.state == TaskState::Running)
                m->overlap = true;
        const int call = static_cast<int>(m->installOrder.size());
        m->installOrder.push_back(app.appId);
        if (call == m->failCall)
            throw std::runtime_error("network timeout while fetching " + app.appId);
        const auto size = artifactFor(app, hostArch())->size;
        m->tasks[app.appId] = {TaskState::Running, size / 3, size, {}};
    };
    s.cancel = [m](const std::string& id) {
        std::lock_guard l(m->mutex);
        m->cancelled.push_back(id);
        m->tasks[id].state = TaskState::Cancelled;
    };
    s.open = [](const std::string&) {};
    s.uninstall = [m](const std::string& id, bool) {
        std::lock_guard l(m->mutex);
        m->installed.erase(id);
    };
    s.probe = [](const Artifact&, Region, std::stop_token) { return std::vector<Probe>{}; };
    s.preferencesFile = prefs.toStdString();
    s.previousVersions = [m] {
        std::lock_guard l(m->mutex);
        return m->previous;
    };
    s.restorePrevious = [m](const std::string& id, const std::string& confirmed) {
        std::lock_guard l(m->mutex);
        m->restores.push_back({id, confirmed});
        auto entry = m->previous.find(id);
        if (entry == m->previous.end())
            throw std::runtime_error("No previous version retained");
        if (confirmed != entry->second)
            throw std::runtime_error("Previous version changed before restore");
        m->installed[id] = entry->second;
        m->previous.erase(entry);
    };
    return s;
}
void finishTask(Wave11Model& m, const std::string& id, bool ok) {
    std::lock_guard l(m.mutex);
    auto& task = m.tasks[id];
    if (!ok) {
        task = {TaskState::Paused, task.done, task.total, "digest mismatch"};
        return;
    }
    m.previous[id] = m.installed[id];
    m.installed[id] = catalogApp(m.catalog, id).version;
    task = {TaskState::Installed, task.total, task.total, {}};
}
QMessageBox* rollbackBox(StoreWindow& w) {
    for (auto* box : w.findChildren<QMessageBox*>("rollback_confirmation"))
        if (box->isVisible())
            return box;
    return nullptr;
}
QMessageBox* openRollback(StoreWindow& w, const std::string& id) {
    quick(w, "restore_" + q(id));
    until([&] { return rollbackBox(w); }, "Rollback confirmation did not open");
    auto* box = rollbackBox(w);
    require(box->button(QMessageBox::Yes) && box->button(QMessageBox::No),
            "Rollback confirmation must use standard Yes/No buttons");
    return box;
}
size_t restoreCount(Wave11Model& m) {
    std::lock_guard l(m.mutex);
    return m.restores.size();
}
void myAppsMatrix(StoreWindow& w, Wave11Model& m, bool zh, const QString& prefix) {
    quick(w, "myapps");
    until([&] { return shown<QPushButton>(w, "update_all"); }, "Update All missing for several updates");
    auto* banner = shown<QLabel>(w, "update_banner");
    require(banner && banner->text().contains(QString::number(m.stale.size())) && han(banner->text()) == zh,
            "Update banner lacks the localized update count");
    auto* updateAll = shown<QPushButton>(w, "update_all");
    require(updateAll->isEnabled() && han(updateAll->text()) == zh, "Update All unavailable or not localized");
    require(!shown<QPushButton>(w, "stop_updates"), "Stop updates shown without a batch");
    require(shown<QPushButton>(w, "restore_gimp") && shown<QPushButton>(w, "restore_gimp")->isEnabled(),
            "Restore previous version missing");
    for (const auto& id : m.stale)
        require(!shown<QPushButton>(w, "restore_" + q(id)) && shown<QPushButton>(w, "install_" + q(id)),
                "Outdated app row wrong: " + id);
    geometry(w);
    shot(w, prefix + "-w11-myapps.png");
    const auto wide = w.size();
    w.resize(640, 760);
    settle();
    geometry(w);
    shot(w, prefix + "-w11-myapps-narrow.png");
    w.resize(wide);
    settle();
    const auto& gimp = catalogApp(m.catalog, "gimp");
    auto* box = openRollback(w, "gimp");
    const auto message = box->text() + "\n" + box->informativeText();
    require(message.contains(kGimpPrevious) && message.contains(displayName(gimp, zh)) && han(message) == zh,
            "Rollback confirmation lacks localized app and version");
    require(!zh || box->button(QMessageBox::Yes)->text() != "删除", "Rollback confirmation says delete");
    if (auto* b = shown<QPushButton>(w, "update_all"); b && b->isEnabled()) {
        b->click(); // must be refused while the rollback decision is pending
        settle(300);
    }
    {
        std::lock_guard l(m.mutex);
        require(m.installOrder.empty(), "Update All overlapped a pending rollback");
    }
    require(rollbackBox(w) == box, "Rollback confirmation closed unexpectedly");
    geometry(*box);
    composite(w, *box, prefix + "-w11-rollback-dialog");
    box->button(QMessageBox::No)->click();
    settle(250);
    {
        std::lock_guard l(m.mutex);
        require(m.restores.empty() && m.installed["gimp"] == gimp.version && m.previous.contains("gimp"),
                "Rejected rollback changed the app");
    }
    until([&] {
        auto* b = shown<QPushButton>(w, "update_all");
        return shown<QPushButton>(w, "restore_gimp") && b && b->isEnabled();
    }, "Rejected rollback did not release actions");
    w.resize(640, 760);
    settle();
    box = openRollback(w, "gimp");
    geometry(*box, false);
    require(box->width() <= w.width(), "Rollback dialog exceeds narrow window width");
    composite(w, *box, prefix + "-w11-rollback-dialog-narrow");
    box->button(QMessageBox::Yes)->click();
    until([&] { return restoreCount(m) == 1; }, "Confirmed rollback did not call restorePrevious");
    until([&] { return !shown<QPushButton>(w, "restore_gimp"); }, "Restore still offered after rollback");
    settle(500);
    std::lock_guard l(m.mutex);
    const auto& call = m.restores.front();
    require(m.restores.size() == 1 && call.id == "gimp" && call.expected == kGimpPrevious,
            "Rollback passed the wrong app or version");
    require(m.installed["gimp"] == kGimpPrevious && !m.previous.contains("gimp"), "Rollback state not applied");
}
void wave11Matrix(const Catalog& c, bool zh, const QString& prefs, const QString& prefix, bool detailShots) {
    auto m = wave11Model(c);
    StoreWindow w(wave11Services(m, prefs));
    w.resize(1120, 980);
    w.show();
    until([&] { return allRows(w, c); }, "Signed catalog rows did not load");
    settle();
    std::map<std::string, std::string> installed;
    {
        std::lock_guard l(m->mutex);
        installed = m->installed;
    }
    discoverCards(w, c, zh, installed);
    categoryCoverage(w, c, zh);
    searchAll(w, c, zh);
    geometry(w);
    shot(w, prefix + "-w11-discover.png");
    fullLength(w, c, prefix + "-w11-discover-full.png", 1120);
    w.resize(640, 760);
    settle();
    discoverCards(w, c, zh, installed);
    geometry(w);
    shot(w, prefix + "-w11-discover-narrow.png");
    fullLength(w, c, prefix + "-w11-discover-full-narrow.png", 640);
    w.resize(1120, 980);
    settle();
    detailPages(w, c, zh, detailShots ? prefix : QString());
    myAppsMatrix(w, *m, zh, prefix);
}
enum class Batch { FailFirst, FailMiddle, Stop };
void batchScenario(const Catalog& c, const QString& prefs, const QString& shotPath, Batch mode) {
    auto m = wave11Model(c);
    if (mode == Batch::FailFirst)
        m->failCall = 0;
    StoreWindow w(wave11Services(m, prefs));
    w.resize(1120, 980);
    w.show();
    until([&] { return allRows(w, c); }, "Batch catalog did not load");
    quick(w, "myapps");
    until([&] { return shown<QPushButton>(w, "update_all"); }, "Update All missing");
    quick(w, "update_all");
    auto started = [&](size_t n) {
        std::lock_guard l(m->mutex);
        return m->installOrder.size() >= n;
    };
    until([&] { return started(1) && shown<QPushButton>(w, "stop_updates"); }, "Batch did not start");
    for (const auto& id : m->stale)
        if (auto* b = shown<QPushButton>(w, "install_" + q(id)))
            require(!b->isEnabled(), "Per-app update overlaps the batch: " + id);
    if (auto* restore = shown<QPushButton>(w, "restore_gimp"))
        require(!restore->isEnabled(), "Rollback overlaps the batch");
    if (mode == Batch::Stop) {
        shot(w, shotPath);
        quick(w, "stop_updates");
        until([&] { return !shown<QPushButton>(w, "stop_updates"); }, "Stop did not end the batch");
        settle(900);
        std::lock_guard l(m->mutex);
        require(m->installOrder.size() == 1, "Stop did not prevent pending updates");
        require(m->cancelled == std::vector<std::string>{m->installOrder.front()}, "Stop did not cancel the active update");
        return;
    }
    for (size_t step = 0; step < m->stale.size(); ++step) {
        until([&] { return started(step + 1); }, "Next update did not start after the previous one ended");
        if (mode == Batch::FailFirst && step == 0)
            continue; // install() threw; the queue must move on without help.
        settle(700); // longer than the window's 450 ms poll
        std::string id;
        {
            std::lock_guard l(m->mutex);
            require(m->installOrder.size() == step + 1, "Next update started before the active one finished");
            id = m->installOrder[step];
        }
        if (step == 1)
            shot(w, shotPath);
        finishTask(*m, id, !(mode == Batch::FailMiddle && step == 1));
    }
    until([&] { return !shown<QPushButton>(w, "stop_updates") && shown<QLabel>(w, "update_summary"); },
          "Batch did not finish with a summary");
    std::vector<std::string> order;
    {
        std::lock_guard l(m->mutex);
        require(!m->overlap, "Two updates ran at once");
        order = m->installOrder;
    }
    auto sorted = order, expected = m->stale;
    std::sort(sorted.begin(), sorted.end());
    std::sort(expected.begin(), expected.end());
    require(sorted == expected, "Every eligible app must be attempted exactly once");
    const auto failed = order[mode == Batch::FailFirst ? 0 : 1];
    const auto summary = shown<QLabel>(w, "update_summary")->text();
    require(summary.contains(displayName(catalogApp(c, failed), false)), "Partial summary does not name " + failed);
    for (const auto& id : order)
        if (id != failed) {
            require(!summary.contains(displayName(catalogApp(c, id), false)), "Summary marks success as failure");
            until([&] { return shown<QPushButton>(w, "restore_" + q(id)); }, "Updated app offers no rollback");
        }
    require(shown<QPushButton>(w, "install_" + q(failed)), "Failed app cannot be retried");
}
// Data shown in the dialog is what restore receives, even if state changes meanwhile.
void staleRollback(const Catalog& c, const QString& prefs) {
    auto m = wave11Model(c);
    StoreWindow w(wave11Services(m, prefs));
    w.resize(1120, 980);
    w.show();
    until([&] { return allRows(w, c); }, "Rollback catalog did not load");
    quick(w, "myapps");
    until([&] { return shown<QPushButton>(w, "restore_gimp"); }, "Restore missing");
    auto* box = openRollback(w, "gimp");
    {
        std::lock_guard l(m->mutex);
        m->previous["gimp"] = "2.10.36"; // another process replaced the retained version
    }
    settle(700);
    require(rollbackBox(w) == box && restoreCount(*m) == 0, "Refresh disturbed the open confirmation");
    box->button(QMessageBox::Yes)->click();
    until([&] { return restoreCount(*m) == 1; }, "Confirmed rollback not called");
    auto report = [&]() -> QMessageBox* {
        for (auto* other : w.findChildren<QMessageBox*>())
            if (other->isVisible() && other->objectName() != "rollback_confirmation")
                return other;
        return nullptr;
    };
    until([&] { return report() && !rollbackBox(w); }, "Rejected stale rollback not reported");
    report()->accept();
    settle(300);
    std::lock_guard l(m->mutex);
    const auto& call = m->restores.front();
    require(call.id == "gimp" && call.expected == kGimpPrevious,
            "restorePrevious did not receive the confirmed version");
    require(m->installed["gimp"] == catalogApp(c, "gimp").version, "Stale rollback changed the app");
}
} // namespace
