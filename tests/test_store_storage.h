#pragma once
#include "core/storage_internal.h"
#include <fcntl.h>

void storeStorageTests() {
    {
        Fixture f;
        Store store(f.state, f.cache);
        auto empty = store.storageUsage();
        check(empty.activeBytes == 0 && empty.previousBytes == 0 && empty.cacheBytes == 0 &&
              empty.activeClosureBytes == 0 && empty.previousClosureBytes == 0, "empty storage accounting differs");
        const auto hash = digest("verified bytes");
        atomicWrite(f.cache / (hash + ".blob"), "1234567");
        atomicWrite(f.cache / (hash + ".part"), "123");
        atomicWrite(f.cache / "personal.blob", "keep");
        atomicWrite(f.cache / (hash + ".banned.json"), "keep ban metadata");
        check(store.storageUsage().cacheBytes == 10, "cache logical payload accounting incorrect");
        {
            Lock lease(f.cache / (hash + ".use.lock"), {}, true, true);
            Store other(f.state, f.cache);
            const auto skipped = other.clearDownloadCache();
            check(skipped.busy == 2 && skipped.removed == 0 && skipped.reclaimedBytes == 0,
                  "cross-instance payload consumer lease ignored");
        }
        {
            Lock transfer(f.cache / (hash + ".lock"));
            check(store.clearDownloadCache().busy == 2, "active transfer lock ignored");
        }
        auto cleaned = store.clearDownloadCache();
        check(cleaned.reclaimedBytes == 10 && cleaned.removed == 2 && cleaned.busy == 0 &&
              store.storageUsage().cacheBytes == 0, "cache cleanup result incorrect");
        check(read(f.cache / "personal.blob") == "keep" &&
              read(f.cache / (hash + ".banned.json")) == "keep ban metadata", "cache cleanup removed unrelated metadata");
        check(store.clearDownloadCache().removed == 0, "cache cleanup not idempotent");
        atomicWrite(f.cache / (digest("") + ".part"), "");
        const auto zero = store.clearDownloadCache();
        check(zero.removed == 1 && zero.reclaimedBytes == 0, "zero-byte cache removal count incorrect");
        fs::create_symlink(f.artifact, f.cache / (hash + ".blob"));
        bool refused{};
        try { store.clearDownloadCache(); } catch (...) { refused = true; }
        check(refused && read(f.artifact) == "verified bytes", "cache cleanup followed payload symlink");
        fs::remove(f.cache / (hash + ".blob"));
        fs::create_hard_link(f.artifact, f.cache / (hash + ".blob"));
        refused = false;
        try { store.clearDownloadCache(); } catch (...) { refused = true; }
        check(refused && fs::file_size(f.artifact) == 14, "cache cleanup accepted payload hardlink");
        fs::remove(f.cache / (hash + ".blob"));
        fs::create_directory_symlink(f.cache, f.root / "cache-alias");
        Store alias(f.state, f.root / "cache-alias");
        atomicWrite(f.cache / (hash + ".blob"), "keep");
        refused = false;
        try { alias.clearDownloadCache(); } catch (...) { refused = true; }
        check(refused && read(f.cache / (hash + ".blob")) == "keep", "symlinked cache boundary cleanup accepted");
        Store trailing(f.state, fs::path((f.root / "cache-alias").string() + "/"));
        refused = false;
        try { trailing.clearDownloadCache(); } catch (...) { refused = true; }
        check(refused && read(f.cache / (hash + ".blob")) == "keep", "trailing slash bypassed cache boundary check");
        chmod(f.cache.c_str(), 0777);
        refused = false;
        try { store.clearDownloadCache(); } catch (...) { refused = true; }
        chmod(f.cache.c_str(), 0700);
        check(refused, "unsafe cache directory permissions accepted");
    }
    {
        Fixture f;
        Store store(f.state, f.cache);
        store.install(f.app(), Region::Global);
        check(wait(store, "vlc").state == TaskState::Installed, "storage fixture install failed");
        check(store.storageUsage().previousClosureBytes == 0, "empty previous closure marked unmeasured");
        store.install(f.app("vlc", "2"), Region::Global);
        check(wait(store, "vlc").state == TaskState::Installed, "storage fixture upgrade failed");
        const auto before = store.storageUsage();
        const auto ledger = read(f.state / "installed.json");
        const auto m = manifest(f.state);
        const auto& app = m.at("apps").at("vlc");
        const fs::path current = app.at("root").get<std::string>();
        const fs::path previous = app.at("previous").at("root").get<std::string>();
        check(before.activeBytes == ledger.size() + fs::read_symlink(current).string().size() &&
              before.previousBytes == fs::read_symlink(previous).string().size(), "root/manifest logical sizes incorrect");
        check(!before.activeClosureBytes && !before.previousClosureBytes, "unmeasured closure reported as zero");
        atomicWrite(f.root / "config/personal", "keep");
        const auto desktop = read(f.menu / "nixharbor-vlc.desktop");
        {
            Lock busy(f.state / "locks/vlc.lock");
            check(store.removePreviousBackups().busy == 1 && store.previousVersions().at("vlc") == "1",
                  "previous cleanup ignored app lock");
        }
        auto malformed = m;
        malformed["apps"]["vlc"]["previous"]["root"] = current.string();
        atomicWrite(f.state / "installed.json", malformed.dump(2));
        bool refused{};
        try { store.removePreviousBackups(); } catch (...) { refused = true; }
        check(refused && fs::is_symlink(fs::symlink_status(current)), "malformed previous alias removed active root");
        atomicWrite(f.state / "installed.json", ledger);
        fs::create_directory_symlink(f.state, f.root / "state-alias");
        Store alias(f.root / "state-alias", f.cache);
        refused = false;
        try { alias.removePreviousBackups(); } catch (...) { refused = true; }
        check(refused && fs::is_symlink(fs::symlink_status(previous)), "symlinked state boundary cleanup accepted");
        const auto result = store.removePreviousBackups();
        const auto after = store.storageUsage();
        check(result.removed == 1 && result.busy == 0 && result.reclaimedBytes ==
                  before.previousBytes + ledger.size() - read(f.state / "installed.json").size(),
              "previous cleanup exact manifest shrink accounting incorrect");
        check(after.previousBytes == 0 && store.previousVersions().empty() &&
              fs::is_symlink(fs::symlink_status(current)) && !fs::exists(fs::symlink_status(previous)) &&
              read(f.menu / "nixharbor-vlc.desktop") == desktop && read(f.root / "config/personal") == "keep",
              "previous cleanup changed active launcher or personal data");
        store.open("vlc");
        check(f.launches == 1, "active app did not launch after previous cleanup");
        check(store.removePreviousBackups().removed == 0, "previous cleanup not idempotent");
    }
    {
        Fixture f;
        safeDir(f.state / "roots");
        Json apps = Json::object();
        for (const auto& [id, audit] : specs()) {
            const auto root = f.state / "roots" / (id + "-active");
            fs::create_directory_symlink(f.root, root);
            apps[id] = Json{{"version", "2"}, {"root", root.string()}, {"recipe", "nixpkgs-attr"}};
        }
        const auto previous = f.state / "roots/vlc-previous";
        fs::create_directory_symlink(f.root, previous);
        apps["vlc"]["previous"] = Json{{"version", "1"}, {"root", previous.string()}, {"recipe", "nixpkgs-attr"}};
        atomicWrite(f.state / "installed.json", Json{{"schema", 2}, {"transaction", ""}, {"apps", apps}}.dump());
        Store store(f.state, f.cache);
        const auto before = store.storageUsage();
        const auto result = store.removePreviousBackups();
        const auto after = store.storageUsage();
        const auto oldBytes = before.activeBytes + before.previousBytes, newBytes = after.activeBytes + after.previousBytes;
        check(result.removed == 1 && result.reclaimedBytes == (oldBytes > newBytes ? oldBytes - newBytes : 0),
              "compact imported manifest growth overstated cleanup reclamation");
    }
    // Rename-before-fsync failure retains orphan backup roots until safe startup recovery.
    {
        Fixture f;
        Store store(f.state, f.cache);
        store.install(f.app(), Region::Global);
        check(wait(store, "vlc").state == TaskState::Installed, "cleanup recovery fixture install failed");
        store.install(f.app("vlc", "2"), Region::Global);
        check(wait(store, "vlc").state == TaskState::Installed, "cleanup recovery fixture update failed");
        const auto before = manifest(f.state);
        const fs::path previous = before.at("apps").at("vlc").at("previous").at("root").get<std::string>();
        const fs::path current = before.at("apps").at("vlc").at("root").get<std::string>();
        f.faultStage = "storage-manifest-renamed";
        bool interrupted{};
        try { store.removePreviousBackups(); } catch (...) { interrupted = true; }
        f.faultStage.clear();
        check(interrupted && !manifest(f.state).at("apps").at("vlc").contains("previous") &&
              fs::is_symlink(fs::symlink_status(previous)), "interrupted cleanup discarded backup before metadata commit");
        Store recovered(f.state, f.cache);
        check(!fs::exists(fs::symlink_status(previous)) && fs::is_symlink(fs::symlink_status(current)),
              "interrupted cleanup root recovery changed active generation");
        recovered.open("vlc");
        check(f.launches == 1, "app launch failed after cleanup recovery");
    }
    // The shared lease extends beyond fetch completion into Nix's source consumer.
    {
        Fixture f;
        const auto hash = digest("verified bytes");
        atomicWrite(f.cache / (hash + ".blob"), "verified bytes");
        auto h = hooks();
        h.fetch = [&](const Artifact&, Region, const fs::path&, std::stop_token, Progress p) {
            p(14, 14);
            return f.cache / (hash + ".blob");
        };
        setTestHooks(h);
        Store store(f.state, f.cache), other(f.state, f.cache);
        f.blockRoot = true;
        store.install(f.app(), Region::Global);
        for (int i = 0; i < 500 && !f.rootReady; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        const bool ready = f.rootReady;
        const auto skipped = other.clearDownloadCache();
        const bool preserved = fs::exists(f.cache / (hash + ".blob"));
        f.blockRoot = false;
        check(ready && skipped.busy == 1 && preserved, "Nix consumer payload lease ended after transfer");
        check(wait(store, "vlc").state == TaskState::Installed, "Nix consumer fixture install failed");
        check(other.clearDownloadCache().reclaimedBytes == 14, "completed consumer retained cache lease");
    }
    {
        Fixture f;
        const auto hash = digest("verified bytes");
        atomicWrite(f.cache / (hash + ".blob"), "verified bytes");
        Store store(f.state, f.cache);
        int ready[2], release[2];
        check(pipe(ready) == 0 && pipe(release) == 0, "storage lock test pipe failed");
        const auto child = fork();
        check(child >= 0, "storage lock test fork failed");
        if (!child) {
            close(ready[0]); close(release[1]);
            try {
                Lock lease(f.cache / (hash + ".use.lock"), {}, true, true);
                const char token = 'x'; ::write(ready[1], &token, 1);
                char go; ::read(release[0], &go, 1);
                _exit(0);
            } catch (...) { _exit(2); }
        }
        close(ready[1]); close(release[0]);
        char token; const bool locked = ::read(ready[0], &token, 1) == 1;
        const auto result = store.clearDownloadCache();
        ::write(release[1], "x", 1);
        close(ready[0]); close(release[1]);
        int status{}; waitpid(child, &status, 0);
        check(locked && result.busy == 1 && result.removed == 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0,
              "cross-process cache lifetime lock ignored");
        check(store.clearDownloadCache().removed == 1, "cross-process cache lease leaked");
    }
    storeClosureTests();
}
