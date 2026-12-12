// Included by test_store_history.h after the fixture helpers.
void orphanAndBusyInstallTests() {
    Fixture f;
    {
        Store store(f.state, f.cache);
        f.failAfterRoot = true;
        store.install(f.app(), Region::Global);
        check(wait(store, "vlc").state == TaskState::Paused, "post-root build failure ignored");
        exactRoots(f);
        f.failAfterRoot = false;
    }
    f.crashAfterRoot = true;
    auto child = fork();
    check(child >= 0, "orphan crash fork failed");
    if (!child) {
        Store store(f.state, f.cache);
        store.install(f.app(), Region::Global);
        (void)wait(store, "vlc");
        _exit(91);
    }
    int result{};
    check(waitpid(child, &result, 0) == child && WIFEXITED(result) && WEXITSTATUS(result) == 78,
          "build crash checkpoint missed");
    f.crashAfterRoot = false;
    check(!fs::is_empty(f.state / "roots"), "crashed build did not leave orphan fixture");
    {
        Store a(f.state, f.cache);
        exactRoots(f);
        f.blockRoot = true;
        f.rootReady = false;
        struct Release {
            std::atomic<bool>& flag;
            ~Release() { flag = false; }
        } release{f.blockRoot};
        a.install(f.app("vlc", "1.0.0"), Region::Global);
        until([&] { return f.rootReady.load(); });
        fs::path live;
        {
            std::lock_guard guard(f.mutex);
            const auto arg = std::find(f.lastArgs.begin(), f.lastArgs.end(), "--out-link");
            live = *std::next(arg);
        }
        Store b(f.state, f.cache); // Startup pruning must skip the active app lock.
        check(b.installed().empty() && fs::is_symlink(live), "concurrent sweep deleted live build root");
        installVersion(b, f, "1.0.0", "gimp");
        check(fs::is_symlink(live), "unrelated app commit pruned live build root");
        const int before = f.builds;
        b.install(f.app("vlc", "1.0.0"), Region::Global);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        check(f.builds == before, "busy same-app install bypassed serialization");
        f.blockRoot = false;
        check(wait(a, "vlc").state == TaskState::Installed && wait(b, "vlc").state == TaskState::Installed,
              "busy install did not recheck committed ledger");
        check(f.builds == before && b.previousVersions().empty(), "busy install built duplicate or false history");
        exactRoots(f);
        installVersion(a, f, "2.0.0");
        f.block = true;
        Release releaseFetch{f.block};
        const int fetches = f.fetches;
        a.install(f.app("vlc", "3.0.0"), Region::Global);
        until([&] { return f.fetches > fetches; });
        const auto ledger = read(f.state / "installed.json");
        const auto launcher = read(f.menu / "nixharbor-vlc.desktop");
        rejects([&] { a.restorePrevious("vlc", "1.0.0"); }, "restore accepted a running same-instance job");
        rejects([&] { a.restorePrevious("vlc", "stale"); }, "stale restore accepted a running job");
        check(read(f.state / "installed.json") == ledger &&
                  read(f.menu / "nixharbor-vlc.desktop") == launcher,
              "busy restore changed the ledger or launcher");
        f.block = false;
        check(wait(a, "vlc").state == TaskState::Installed && a.installed().at("vlc") == "3.0.0",
              "busy or stale restore cancelled the running install");
        rejects([&] { a.restorePrevious("vlc", "1.0.0"); }, "stale previous version restored");
        a.restorePrevious("vlc", "2.0.0");
        check(a.installed().at("vlc") == "2.0.0" && a.previousVersions().empty(),
              "restore did not consume the validated previous version");
        exactRoots(f);
    }
}

struct UnblockOnExit {
    std::atomic<bool>& flag;
    ~UnblockOnExit() { flag = false; }
};
void readOnlyStorePollingTests() {
    Fixture f;
    Store store(f.state, f.cache);
    check(fs::is_empty(f.state / "locks"), "startup locked apps without orphan candidates");
    installVersion(store, f, "1.0.0");
    installVersion(store, f, "2.0.0");
    const auto value = manifest(f.state);
    const fs::path retained = value["apps"]["vlc"]["previous"]["root"].get<std::string>();
    const auto ledger = read(f.state / "installed.json");
    const auto launcher = read(f.menu / "nixharbor-vlc.desktop");
    const auto orphan = f.state / "roots/gimp-orphan";
    const auto unknown = f.state / "roots/unknown-orphan";
    fs::create_directory_symlink(f.root, orphan);
    fs::create_directory_symlink(f.root, unknown);
    atomicWrite(f.state / "roots/gimp-plain", "unmanaged file");
    for (int i = 0; i < 5; ++i)
        check(store.installed().at("vlc") == "2.0.0" && store.previousVersions().at("vlc") == "1.0.0",
              "polling lost version history");
    check(fs::is_symlink(orphan) && !fs::exists(f.state / "locks/gimp.lock"),
          "read-only polling swept roots or acquired unrelated app locks");
    check(read(f.state / "installed.json") == ledger && read(f.menu / "nixharbor-vlc.desktop") == launcher,
          "read-only polling rewrote state");
    chmod((retained / "bin/vlc").c_str(), 0600);
    check(store.previousVersions().empty(), "history offered a non-executable retained generation");
    chmod((retained / "bin/vlc").c_str(), 0700);
    fs::remove(retained / "bin/vlc");
    check(store.previousVersions().empty(), "history offered a retained generation without a launcher");
    check(read(f.state / "installed.json") == ledger && fs::is_symlink(retained),
          "history poll mutated an unusable retained generation");
    // A real recovery may prune, while preserving unowned entries and targets.
    atomicWrite(f.state / "transaction.json", Json{{"id", "vlc"}, {"transaction", "interrupted"},
                                                   {"desktop", launcher}}.dump());
    atomicWrite(f.menu / "nixharbor-vlc.desktop", "interrupted desktop");
    check(store.installed().at("vlc") == "2.0.0", "polling did not recover a journal");
    check(!fs::exists(fs::symlink_status(orphan)) && fs::is_symlink(unknown) && fs::exists(f.root) &&
              read(f.state / "roots/gimp-plain") == "unmanaged file" &&
              read(f.menu / "nixharbor-vlc.desktop") == launcher &&
              !fs::exists(f.state / "transaction.json"), "poll recovery failed safe orphan cleanup");
    fs::remove(f.state / "locks/gimp.lock");
    {
        Lock guard(f.state / "store.lock");
        pruneRoots(f.state, manifest(f.state));
    }
    check(!fs::exists(f.state / "locks/gimp.lock") && !fs::exists(f.state / "locks/firefox.lock"),
          "prune acquired app locks without orphan candidates");
}
void staleRestoreTests() {
    Fixture f;
    Store a(f.state, f.cache), b(f.state, f.cache);
    installVersion(a, f, "1.0.0");
    installVersion(a, f, "2.0.0");
    const auto expected = a.previousVersions().at("vlc");
    installVersion(b, f, "3.0.0");
    const auto ledger = read(f.state / "installed.json");
    const auto launcher = read(f.menu / "nixharbor-vlc.desktop");
    const auto orphan = f.state / "roots/vlc-stale-orphan";
    fs::create_directory_symlink(f.root, orphan);
    rejects([&] { a.restorePrevious("vlc", expected); }, "stale expected history restored");
    check(read(f.state / "installed.json") == ledger && read(f.menu / "nixharbor-vlc.desktop") == launcher &&
              fs::is_symlink(orphan), "stale restore mutated ledger, launcher, or roots");
    // Even journal recovery must wait for a valid restore request.
    const auto journal = Json{{"id", "vlc"}, {"transaction", "interrupted"}, {"desktop", launcher}}.dump();
    atomicWrite(f.state / "transaction.json", journal);
    atomicWrite(f.menu / "nixharbor-vlc.desktop", "pending recovery");
    rejects([&] { a.restorePrevious("vlc", expected); }, "stale restore replayed a journal");
    check(read(f.state / "transaction.json") == journal && read(f.state / "installed.json") == ledger &&
              read(f.menu / "nixharbor-vlc.desktop") == "pending recovery",
          "stale restore performed recovery writes");
    a.restorePrevious("vlc", "2.0.0");
    check(a.installed().at("vlc") == "2.0.0" && a.previousVersions().empty(), "valid expected restore failed");
    exactRoots(f);
}
void restoreDuringExternalInstallTests() {
    Fixture f;
    Store a(f.state, f.cache), b(f.state, f.cache);
    installVersion(a, f, "1.0.0");
    installVersion(a, f, "2.0.0");
    f.blockRoot = true;
    f.rootReady = false;
    UnblockOnExit release{f.blockRoot};
    b.install(f.app("vlc", "3.0.0"), Region::Global);
    until([&] { return f.rootReady.load(); });
    std::promise<void> started;
    auto waiting = std::async(std::launch::async, [&] {
        started.set_value();
        try {
            a.restorePrevious("vlc", "1.0.0");
            return false;
        } catch (const std::exception&) {
            return true;
        }
    });
    started.get_future().wait();
    const bool serialized = waiting.wait_for(std::chrono::milliseconds(40)) == std::future_status::timeout;
    f.blockRoot = false; // Release before assertions/future destruction on failure.
    check(wait(b, "vlc").state == TaskState::Installed, "restore cancelled another instance's install");
    const bool rejected = waiting.get();
    check(serialized && rejected && a.installed().at("vlc") == "3.0.0" &&
              a.previousVersions().at("vlc") == "2.0.0", "restore did not validate history under app/store locks");
    exactRoots(f);
}
void cancelBeforeFetchTests() {
    Fixture f;
    Store store(f.state, f.cache);
    installVersion(store, f, "1.0.0");
    installVersion(store, f, "2.0.0");
    const auto ledger = read(f.state / "installed.json");
    const auto launcher = read(f.menu / "nixharbor-vlc.desktop");
    const int fetches = f.fetches, builds = f.builds;
    f.appLocked = false;
    f.blockAppLock = true;
    UnblockOnExit release{f.blockAppLock};
    store.install(f.app("vlc", "3.0.0"), Region::Global);
    until([&] { return f.appLocked.load(); });
    store.cancel("vlc");
    rejects([&] { store.restorePrevious("vlc", "1.0.0"); }, "restore raced a nonterminal cancelled worker");
    f.blockAppLock = false;
    check(wait(store, "vlc").state == TaskState::Cancelled && f.fetches == fetches && f.builds == builds,
          "worker fetched or built after cancellation at app guard");
    check(read(f.state / "installed.json") == ledger && read(f.menu / "nixharbor-vlc.desktop") == launcher,
          "cancelled worker changed committed installation");
    store.restorePrevious("vlc", "1.0.0");
    check(store.installed().at("vlc") == "1.0.0" && store.previousVersions().empty() &&
              store.tasks().at("vlc").state == TaskState::Installed, "cancelled worker beat the restore");
    exactRoots(f);
}
