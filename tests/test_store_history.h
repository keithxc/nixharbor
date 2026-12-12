// Included after Fixture in test_store.cpp; all execution stays inside its isolated sandbox.
template <class F> void rejects(F action, const char* message) {
    bool rejected = false;
    try {
        action();
    } catch (const std::exception&) {
        rejected = true;
    }
    check(rejected, message);
}
template <class F> void until(F ready) {
    for (int i = 0; i < 500; ++i) {
        if (ready())
            return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    throw std::runtime_error("Timed out waiting for mock build boundary");
}
void installVersion(Store& store, Fixture& f, const std::string& version,
                    const std::string& id = "vlc") {
    store.install(f.app(id, version), Region::Global);
    const auto task = wait(store, id);
    if (task.state != TaskState::Installed || !task.error.empty())
        throw std::runtime_error("Mock install failed: " + task.error);
    check(task.done == task.total, "successful task has incomplete progress");
}
void exactRoots(Fixture& f) {
    const auto value = manifest(f.state);
    std::set<std::string> expected, actual;
    for (const auto& [id, entry] : value.at("apps").items()) {
        expected.insert(entry.at("root").get<std::string>());
        if (entry.contains("previous"))
            expected.insert(entry.at("previous").at("root").get<std::string>());
        check(read(f.menu / ("nixharbor-" + id + ".desktop")) ==
                  desktopEntry(id, fs::path(entry.at("root").get<std::string>())),
              "launcher disagrees with committed ledger");
    }
    for (const auto& item : fs::directory_iterator(f.state / "roots"))
        if (fs::is_symlink(item.symlink_status()))
            actual.insert(item.path().string());
    check(expected == actual, "GC roots differ from current and previous ledger references");
    for (const auto& [id, audit] : specs())
        if (!value.at("apps").contains(id))
            check(!fs::exists(f.menu / ("nixharbor-" + id + ".desktop")),
                  "uninstalled application retained launcher");
}
void versionHistoryTests() {
    Fixture f;
    std::string firstRoot, secondRoot;
    {
        Store store(f.state, f.cache);
        check(store.previousVersions().empty(), "empty store offers rollback");
        rejects([&] { store.restorePrevious("vlc"); }, "empty rollback accepted");
        installVersion(store, f, "1.0.0");
        firstRoot = manifest(f.state)["apps"]["vlc"]["root"].get<std::string>();
        check(store.previousVersions().empty(), "first install offers rollback");
        installVersion(store, f, "2.0.0");
        secondRoot = manifest(f.state)["apps"]["vlc"]["root"].get<std::string>();
        check(store.previousVersions().at("vlc") == "1.0.0", "first previous version missing");
        check(manifest(f.state)["apps"]["vlc"]["previous"]["root"] == firstRoot,
              "update recreated instead of retaining the previous GC root");
        const int before = f.builds;
        installVersion(store, f, "2.0.0");
        check(f.builds == before, "same version unnecessarily built");
        installVersion(store, f, "3.0.0");
        check(!fs::exists(fs::symlink_status(firstRoot)), "second update kept two histories");
        check(manifest(f.state)["apps"]["vlc"]["previous"]["root"] == secondRoot,
              "latest previous GC root changed");
        exactRoots(f);
    }
    {
        Store rebooted(f.state, f.cache);
        const int builds = f.builds, fetches = f.fetches;
        check(rebooted.previousVersions().at("vlc") == "2.0.0", "history lost across reboot");
        safeDir(f.root / "config/vlc");
        atomicWrite(f.root / "config/vlc/settings", "personal");
        rebooted.restorePrevious("vlc");
        check(rebooted.installed().at("vlc") == "2.0.0", "restore did not publish previous version");
        check(manifest(f.state)["apps"]["vlc"]["root"] == secondRoot,
              "restore did not reuse retained root");
        check(rebooted.previousVersions().empty(), "restore offers misleading redo");
        check(f.builds == builds && f.fetches == fetches, "restore rebuilt or downloaded");
        check(rebooted.tasks().at("vlc").state == TaskState::Installed,
              "restore left stale job status");
        rejects([&] { rebooted.restorePrevious("vlc"); }, "history was reusable twice");
        check(read(f.root / "config/vlc/settings") == "personal", "restore deleted user data");
        exactRoots(f);
        installVersion(rebooted, f, "4.0.0");
        const auto previous = manifest(f.state)["apps"]["vlc"]["previous"];
        auto currentRoot = manifest(f.state)["apps"]["vlc"]["root"].get<std::string>();
        fs::remove(currentRoot);
        installVersion(rebooted, f, "4.0.0");
        check(manifest(f.state)["apps"]["vlc"]["previous"] == previous,
              "repair replaced history with the broken current version");
        exactRoots(f);
        currentRoot = manifest(f.state)["apps"]["vlc"]["root"].get<std::string>();
        fs::remove(fs::path(currentRoot) / "bin/vlc");
        installVersion(rebooted, f, "5.0.0");
        check(manifest(f.state)["apps"]["vlc"]["previous"] == previous,
              "update of a broken active generation discarded the older usable fallback");
        exactRoots(f);
        rebooted.uninstall("vlc");
        check(rebooted.previousVersions().empty() && rebooted.tasks().empty(),
              "uninstall retained history or task");
        check(read(f.root / "config/vlc/settings") == "personal", "uninstall deleted user data");
        exactRoots(f);
    }
    // History retains the recipe as well as version/root, including vendor wrappers.
    {
        Store store(f.state, f.cache);
        auto vendor = f.app("qq", "1.0.0");
        vendor.artifacts[0].recipeType = "verified-deb-wrap";
        store.install(vendor, Region::Global);
        check(wait(store, "qq").state == TaskState::Installed, "first wrapper install failed");
        vendor.version = "2.0.0";
        vendor.artifacts[0].recipeType = "verified-appimage-wrap";
        store.install(vendor, Region::Global);
        check(wait(store, "qq").state == TaskState::Installed, "second wrapper install failed");
        store.restorePrevious("qq");
        check(manifest(f.state)["apps"]["qq"]["recipe"] == "verified-deb-wrap",
              "restore lost prior recipe");
        exactRoots(f);
    }
}
void transactionFaultTests() {
    for (const auto& operation : {"update", "restore", "uninstall"})
        for (const auto& stage : {"journal-written", "desktop-renamed", "desktop-written",
                                 "manifest-renamed", "manifest-written"}) {
            if (std::string(operation) == "uninstall" && std::string(stage) == "desktop-renamed")
                continue;
            Fixture f;
            Store store(f.state, f.cache);
            installVersion(store, f, "1.0.0");
            installVersion(store, f, "2.0.0");
            const auto baseline = read(f.state / "installed.json");
            const bool committed = std::string(stage).starts_with("manifest-");
            f.faultStage = stage;
            if (std::string(operation) == "update") {
                store.install(f.app("vlc", "3.0.0"), Region::Global);
                const auto task = wait(store, "vlc");
                check(task.state == (committed ? TaskState::Installed : TaskState::Paused),
                      "transaction fault reported wrong task state");
                if (committed)
                    check(task.error.empty() && task.done == task.total,
                          "committed fsync edge reported an incomplete job");
            } else {
                bool failed = false;
                try {
                    if (std::string(operation) == "restore")
                        store.restorePrevious("vlc");
                    else
                        store.uninstall("vlc");
                } catch (const std::exception&) {
                    failed = true;
                }
                check(failed == !committed, "synchronous operation misreported commit");
            }
            if (!committed)
                check(read(f.state / "installed.json") == baseline, "precommit fault changed ledger");
            else if (std::string(operation) == "uninstall")
                check(store.installed().empty() && store.tasks().empty(), "committed uninstall stale");
            else {
                check(store.installed().at("vlc") == (std::string(operation) == "update" ? "3.0.0" : "1.0.0"),
                      "committed operation published wrong version");
                check(store.previousVersions().empty() == (std::string(operation) == "restore"),
                      "commit retained incorrect history");
            }
            check(!fs::exists(f.state / "transaction.json"), "fault recovery left journal");
            exactRoots(f);
        }
}
void transactionCrashTests() {
    for (const auto& operation : {"initial", "update", "restore", "uninstall"})
        for (const auto& stage : {"journal-written", "desktop-renamed", "desktop-written",
                                 "manifest-renamed", "manifest-written"}) {
            if (std::string(operation) == "uninstall" && std::string(stage) == "desktop-renamed")
                continue;
            Fixture f;
            {
                Store store(f.state, f.cache);
                if (std::string(operation) != "initial") {
                    installVersion(store, f, "1.0.0");
                    installVersion(store, f, "2.0.0");
                }
            }
            safeDir(f.root / "config/vlc");
            atomicWrite(f.root / "config/vlc/personal", "keep through crash");
            const auto baseline = manifest(f.state);
            f.crashStage = stage;
            auto child = fork();
            check(child >= 0, "crash test fork failed");
            if (!child) {
                try {
                    Store store(f.state, f.cache);
                    if (std::string(operation) == "restore")
                        store.restorePrevious("vlc");
                    else if (std::string(operation) == "uninstall")
                        store.uninstall("vlc");
                    else {
                        store.install(f.app("vlc", "3.0.0"), Region::Global);
                        (void)wait(store, "vlc");
                    }
                } catch (...) {
                    _exit(90);
                }
                _exit(91);
            }
            int result{};
            check(waitpid(child, &result, 0) == child && WIFEXITED(result) && WEXITSTATUS(result) == 77,
                  "crash checkpoint was not reached");
            f.crashStage.clear();
            const bool committed = std::string(stage).starts_with("manifest-");
            {
                Store recovered(f.state, f.cache);
                if (!committed)
                    check(manifest(f.state) == baseline, "crash before commit changed ledger");
                else if (std::string(operation) == "uninstall")
                    check(recovered.installed().empty(), "crashed uninstall did not commit");
                else {
                    check(recovered.installed().at("vlc") ==
                              (std::string(operation) == "restore" ? "1.0.0" : "3.0.0"),
                          "crash after commit lost version");
                    if (std::string(operation) == "restore")
                        check(recovered.previousVersions().empty(), "crashed restore created redo");
                }
                check(!fs::exists(f.state / "transaction.json"), "reboot left transaction journal");
                check(read(f.root / "config/vlc/personal") == "keep through crash", "crash deleted data");
                exactRoots(f);
            }
            Store secondReboot(f.state, f.cache);
            exactRoots(f); // Recovery and orphan pruning must be idempotent.
        }
}
void legacyHistoryValidationTests() {
    Fixture f;
    {
        Store store(f.state, f.cache);
        installVersion(store, f, "1.0.0");
    }
    auto v1 = manifest(f.state);
    v1["schema"] = 1;
    atomicWrite(f.state / "installed.json", v1.dump());
    const auto launcher = read(f.menu / "nixharbor-vlc.desktop");
    const auto first = v1["apps"]["vlc"]["root"].get<std::string>();
    auto retired = f.state / "roots/vlc-legacy-retired";
    fs::create_directory_symlink(f.root, retired);
    atomicWrite(f.state / "transaction.json",
                Json{{"id", "vlc"}, {"transaction", v1.at("transaction")},
                     {"desktop", desktopEntry("vlc", retired)}, {"previousRoot", retired.string()}}.dump());
    atomicWrite(f.menu / "nixharbor-vlc.desktop", "damaged legacy commit");
    {
        Store store(f.state, f.cache);
        check(manifest(f.state) == v1 && store.previousVersions().empty(), "legacy commit invented history");
        check(!fs::exists(fs::symlink_status(retired)) && read(f.menu / "nixharbor-vlc.desktop") == launcher,
              "committed v1 journal did not finish launcher/root recovery");
        check(fs::exists(f.root), "legacy retirement followed root symlink");
    }
    atomicWrite(f.state / "transaction.json", Json{{"id", "vlc"}, {"transaction", "legacy-pending"},
                                                   {"desktop", launcher}, {"previousRoot", first}}.dump());
    atomicWrite(f.menu / "nixharbor-vlc.desktop", "interrupted legacy launcher");
    {
        Store store(f.state, f.cache);
        check(manifest(f.state) == v1 && store.previousVersions().empty(), "v1 replay invented history");
        check(read(f.menu / "nixharbor-vlc.desktop") == launcher, "v1 journal was not replayed");
        installVersion(store, f, "2.0.0");
        check(manifest(f.state)["schema"] == 2 && store.previousVersions().at("vlc") == "1.0.0",
              "v1 upgrade failed to retain previous version");
    }
    const auto valid = manifest(f.state);
    // Old committed journals can retire their old root, but must keep a root
    // still referenced by a schema-2 previous entry and repair the current launcher.
    atomicWrite(f.state / "transaction.json", Json{{"id", "vlc"}, {"transaction", valid.at("transaction")},
                                                   {"desktop", launcher}, {"previousRoot", first}}.dump());
    atomicWrite(f.menu / "nixharbor-vlc.desktop", "damaged committed launcher");
    {
        Store store(f.state, f.cache);
        exactRoots(f);
        check(store.previousVersions().at("vlc") == "1.0.0", "old journal retired retained history");
    }
    const auto currentLauncher = read(f.menu / "nixharbor-vlc.desktop");
    std::vector<Json> invalid;
    auto mutate = [&](auto change) { auto j = valid; change(j); invalid.push_back(j); };
    mutate([&](Json& j) { j["apps"]["vlc"]["previous"]["root"] = (f.root / "outside").string(); });
    mutate([](Json& j) { j["apps"]["vlc"]["previous"]["version"] = "2.0.0"; });
    mutate([](Json& j) { j["apps"]["vlc"]["previous"]["recipe"] = "verified-deb-wrap"; });
    mutate([](Json& j) { j["apps"]["vlc"]["previous"]["root"] = j["apps"]["vlc"]["root"]; });
    mutate([](Json& j) { j["apps"]["vlc"]["previous"]["previous"] = Json::object(); });
    mutate([](Json& j) { j["apps"]["vlc"]["previous"] = nullptr; });
    mutate([](Json& j) { j["apps"]["vlc"]["extra"] = true; });
    mutate([](Json& j) { j["schema"] = 1; });
    mutate([](Json& j) { j["schema"] = true; });
    mutate([](Json& j) { j["schema"] = 2.0; });
    for (const auto& value : invalid) {
        const auto bytes = value.dump();
        const auto journal = Json{{"id", "vlc"}, {"transaction", valid.at("transaction")},
                                  {"desktop", launcher}, {"previousRoot", first}}.dump();
        atomicWrite(f.state / "installed.json", bytes);
        atomicWrite(f.state / "transaction.json", journal);
        rejects([&] { recover(f.state, f.menu); }, "invalid history accepted by recovery");
        check(read(f.state / "installed.json") == bytes && read(f.state / "transaction.json") == journal &&
                  read(f.menu / "nixharbor-vlc.desktop") == currentLauncher && fs::is_symlink(first),
              "invalid full state caused partial recovery mutation");
    }
    fs::remove(f.state / "transaction.json");
    atomicWrite(f.state / "installed.json", valid.dump());
    Store store(f.state, f.cache);
    // An unavailable retained binary must not consume history or mutate current state.
    fs::remove(first);
    const auto before = read(f.state / "installed.json");
    check(store.previousVersions().empty(), "read-only history offered a missing retained root");
    rejects([&] { store.restorePrevious("vlc"); }, "missing previous root restored");
    check(read(f.state / "installed.json") == before &&
              read(f.menu / "nixharbor-vlc.desktop") == currentLauncher,
          "failed restore consumed history or changed launcher");
}
#include "test_store_concurrency.h"
#include "test_store_cleanup.h"
void storeHistoryTests() {
    versionHistoryTests();
    transactionFaultTests();
    transactionCrashTests();
    legacyHistoryValidationTests();
    orphanAndBusyInstallTests();
    readOnlyStorePollingTests();
    staleRestoreTests();
    restoreDuringExternalInstallTests();
    cancelBeforeFetchTests();
    applicationCleanupTests();
}
