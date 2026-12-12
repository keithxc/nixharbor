#include "store_internal.h"
#include "filesystem_internal.h"
#include "catalog_internal.h"
#include "bundle.h"
#include <algorithm>
#include <fstream>
#include <unistd.h>
namespace nh {
using namespace store_detail;
static bool usable(const std::string& id, const Json& entry) {
    const fs::path root = entry.at("root").get<std::string>();
    const auto bin = root / "bin" / spec(id).bin;
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(root, ec)) && !ec && fs::is_regular_file(bin, ec) && !ec &&
           access(bin.c_str(), X_OK) == 0;
}
Store::Impl::Impl(fs::path s, fs::path c)
    : state(resolveDir(s)), cache(resolveDir(c)), menu(menuDir()), seam(hooks()) {
    stateCleanupAllowed = !fs::is_symlink(fs::symlink_status(s.filename().empty() ? s.parent_path() : s));
    cacheCleanupAllowed = !fs::is_symlink(fs::symlink_status(c.filename().empty() ? c.parent_path() : c));
    safeDir(state);
    safeDir(cache);
    file_detail::ownedDirectory(state);
    file_detail::ownedDirectory(cache);
    safeDir(menu);
    safeDir(state / "roots");
    safeDir(state / "locks");
    file_detail::ownedDirectory(state / "roots");
    file_detail::ownedDirectory(state / "locks");
    Lock guard(state / "store.lock");
    recover(state, menu);
    pruneRoots(state, manifest(state));
}
Store::Impl::~Impl() {
    {
        std::lock_guard guard(mutex);
        for (auto& [id, job] : jobs)
            job->stop.request_stop();
    }
    for (auto& worker : workers)
        worker.wait();
}
void Store::Impl::status(const std::shared_ptr<Job>& job, TaskState s, const std::string& error) {
    std::lock_guard guard(mutex);
    job->task.state = s;
    job->task.error = error;
    if (s == TaskState::Installed && job->task.total)
        job->task.done = job->task.total;
}
void Store::Impl::work(App app, Region region, std::shared_ptr<Job> job,
                       std::optional<std::string> expectedVersion) {
    fs::path root;
    std::unique_ptr<Lock> appGuard;
    bool committed = false;
    const auto stop = job->stop.get_token();
    try {
        if (!seam.linuxPlatform)
            throw std::runtime_error(
                "Install is supported on Linux only / 仅支持 Linux 安装；macOS 可浏览目录");
        auto audit = spec(app.appId);
        if (app.version.empty() || app.version.size() > 128 ||
            app.version.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.+_-") !=
                std::string::npos)
            throw std::runtime_error("Invalid version");
        auto arch = hostArch();
        if (arch != "x86_64-linux" && arch != "aarch64-linux")
            throw std::runtime_error("Unsupported Linux architecture");
        const Artifact* artifact = artifactFor(app, arch);
        if (!artifact)
            throw std::runtime_error("No audited artifact for this architecture");
        const auto& a = *artifact;
        if (a.recipeType != "nixpkgs-attr" && a.recipeType != "verified-deb-wrap" &&
            a.recipeType != "verified-appimage-wrap")
            throw std::runtime_error("Unsupported recipe type");
        if (a.recipeType != "nixpkgs-attr" && app.appId != "wechat" && app.appId != "qq")
            throw std::runtime_error("Vendor wrapper is not audited for this application");
        const auto rev = revision();
        // Keep this lock through recovery and the final task update as well.
        appGuard = std::make_unique<Lock>(state / "locks" / (app.appId + ".lock"), stop);
        if (seam.checkpoint)
            seam.checkpoint("app-locked");
        if (stop.stop_requested())
            throw std::runtime_error("Cancelled");
        {
            Lock guard(state / "store.lock", stop);
            recover(state, menu);
            auto old = manifest(state);
            pruneRoots(state, old, app.appId);
            if (expectedVersion) {
                const std::string actual = old["apps"].contains(app.appId)
                    ? old["apps"][app.appId]["version"].get<std::string>() : "";
                // A concurrent successful identical request is an idempotent
                // repeat. Otherwise stale previews never enqueue an update.
                if (actual != *expectedVersion && actual != app.version)
                    throw std::runtime_error("Installed application changed; preview restore again");
                if (!actual.empty() && actual != app.version) {
                    const auto order = compareReleaseVersions(actual, app.version);
                    if (!order || *order >= 0)
                        throw std::runtime_error("Installed version is newer or cannot be safely compared");
                }
            }
            if (old["apps"].contains(app.appId) && old["apps"][app.appId]["version"] == app.version) {
                const auto launcher = menu / ("nixharbor-" + app.appId + ".desktop");
                if (usable(app.appId, old["apps"][app.appId]) &&
                    fs::is_regular_file(fs::symlink_status(launcher)) &&
                    read(launcher) == desktopEntry(app.appId, fs::path(old["apps"][app.appId]["root"].get<std::string>()))) {
                    status(job, TaskState::Installed);
                    return;
                }
            }
        }
        if (stop.stop_requested())
            throw std::runtime_error("Cancelled");
        if (a.sha256.size() != 64 || a.sha256.find_first_not_of("0123456789abcdef") != std::string::npos)
            throw std::runtime_error("Invalid payload digest");
        // Shared payload lease survives transfer verification and the Nix consumer.
        Lock payloadLease(cache / (a.sha256 + ".use.lock"), stop, true, true);
        auto file = seam.fetch(a, region, cache, stop, [this, job](uint64_t done, uint64_t total) {
            std::lock_guard guard(mutex);
            job->task.done = done;
            job->task.total = total;
        });
        verify(file, a);
        if (stop.stop_requested())
            throw std::runtime_error("Cancelled");
        root = state / "roots" / (app.appId + "-" + nonce());
        // No catalog values are interpreted as source code or executable names.
        std::string nix = seam.nixExecutable();
        if (!fs::path(nix).is_absolute() || nix.find('\0') != std::string::npos)
            throw std::runtime_error("Invalid Nix executable");
        std::vector<std::string> args{nix,
                                      "--extra-experimental-features",
                                      "nix-command flakes",
                                      "build",
                                      "--out-link",
                                      root.string(),
                                      "--file",
                                      (recipeDir() / (a.recipeType + ".nix")).string(),
                                      "--argstr",
                                      "revision",
                                      rev,
                                      "--argstr",
                                      "appId",
                                      app.appId,
                                      "--argstr",
                                      "system",
                                      arch,
                                      "--argstr",
                                      "sha256",
                                      a.sha256,
                                      "--argstr",
                                      "source",
                                      fs::absolute(file).string()};
        if (region == Region::China) {
            // Request the cache only for this invocation. The daemon still enforces its trust policy.
            args.insert(args.end(), {"--option", "extra-substituters",
                                     "https://mirrors.ustc.edu.cn/nix-channels/store?priority=20"});
        }
        seam.execute(args, stop, false);
        if (stop.stop_requested())
            throw std::runtime_error("Cancelled");
        if (!fs::is_symlink(fs::symlink_status(root)) || !fs::is_directory(root))
            throw std::runtime_error("Nix did not create the application gcroot");
        auto executable = root / "bin" / audit.bin;
        if (!fs::is_regular_file(executable) || access(executable.c_str(), X_OK))
            throw std::runtime_error("Audited application launcher missing");
        syncDir(root.parent_path());
        Lock guard(state / "store.lock", stop);
        recover(state, menu);
        auto next = manifest(state);
        Json entry{{"version", app.version}, {"root", root.string()}, {"recipe", a.recipeType}};
        if (next["apps"].contains(app.appId)) {
            auto prior = next["apps"][app.appId];
            if (prior.at("version") != app.version && usable(app.appId, prior)) {
                prior.erase("previous");
                entry["previous"] = std::move(prior);
            } else if (prior.contains("previous") && prior.at("previous").at("version") != app.version &&
                       usable(app.appId, prior.at("previous"))) {
                // Repair/update of a broken active generation keeps the older usable fallback.
                entry["previous"] = prior.at("previous");
            }
        }
        next["apps"][app.appId] = std::move(entry);
        auto desktop = desktopEntry(app.appId, root);
        if (stop.stop_requested())
            throw std::runtime_error("Cancelled");
        transact(state, menu, next, app.appId, &desktop, seam);
        committed = true;
        status(job, TaskState::Installed);
    } catch (const std::exception& e) {
        if (appGuard && !committed) {
            try {
                Lock guard(state / "store.lock");
                recover(state, menu);
                const auto value = manifest(state);
                committed = !root.empty() && value["apps"].contains(app.appId) &&
                            value["apps"][app.appId]["root"] == root.string();
                pruneRoots(state, value, app.appId);
            } catch (...) {
            } // Ambiguous I/O: retain roots and the journal for recovery.
        }
        if (!committed)
            recordFailure(state, app.appId, app.version, stop.stop_requested());
        status(job, committed ? TaskState::Installed :
                   stop.stop_requested() ? TaskState::Cancelled : TaskState::Paused,
               committed ? "" : e.what());
    }
}
Store::Store(fs::path state, fs::path cache)
    : impl(std::make_unique<Impl>(std::move(state), std::move(cache))) {}
Store::~Store() = default;
std::map<std::string, std::string> Store::installed() const {
    Lock guard(impl->state / "store.lock");
    const bool recovered = recover(impl->state, impl->menu);
    std::map<std::string, std::string> result;
    auto value = manifest(impl->state);
    if (recovered)
        pruneRoots(impl->state, value);
    for (auto& [id, entry] : value["apps"].items())
        result[id] = entry.at("version").get<std::string>();
    return result;
}
std::map<std::string, std::string> Store::previousVersions() const {
    Lock guard(impl->state / "store.lock");
    const bool recovered = recover(impl->state, impl->menu);
    const auto value = manifest(impl->state);
    if (recovered)
        pruneRoots(impl->state, value);
    std::map<std::string, std::string> result;
    for (const auto& [id, entry] : value.at("apps").items())
        if (entry.contains("previous") && usable(id, entry.at("previous")))
            result[id] = entry.at("previous").at("version").get<std::string>();
    return result;
}
void Store::restorePrevious(const std::string& id, const std::string& expectedVersion) {
    std::lock_guard operation(impl->apiMutex);
    spec(id);
    if (!impl->seam.linuxPlatform)
        throw std::runtime_error("Restoring installed apps requires Linux / 仅支持 Linux");
    {
        std::lock_guard lock(impl->mutex);
        const auto found = impl->jobs.find(id);
        if (found != impl->jobs.end() && found->second->task.state == TaskState::Running)
            throw std::runtime_error("Application install is running. Please try again when it finishes.");
    }
    Lock appGuard(impl->state / "locks" / (id + ".lock"));
    Lock guard(impl->state / "store.lock");
    // The manifest is the commit point. Reject stale requests before even
    // replaying a journal, so they cannot alter the ledger or launcher.
    auto next = manifest(impl->state);
    if (!next["apps"].contains(id) || !next["apps"][id].contains("previous"))
        throw std::runtime_error("Previous version is unavailable");
    Json restored = next["apps"][id].at("previous");
    if (!expectedVersion.empty() && restored.at("version") != expectedVersion)
        throw std::runtime_error("The previous version changed. Please try again.");
    if (!usable(id, restored))
        throw std::runtime_error("Previous launcher is unavailable");
    recover(impl->state, impl->menu);
    next["apps"][id] = restored;
    auto desktop = desktopEntry(id, fs::path(restored.at("root").get<std::string>()));
    transact(impl->state, impl->menu, next, id, &desktop, impl->seam, "restore");
    std::lock_guard lock(impl->mutex);
    auto job = std::make_shared<Impl::Job>();
    job->task.state = TaskState::Installed;
    impl->jobs[id] = std::move(job);
}
void Store::install(const App& app, Region region) {
    impl->start(app, region, std::nullopt, false);
}
void Store::Impl::start(App app, Region region, std::optional<std::string> expectedVersion, bool rejectRunning) {
    std::lock_guard operation(apiMutex);
    std::lock_guard guard(mutex);
    auto found = jobs.find(app.appId);
    if (found != jobs.end() && found->second->task.state == TaskState::Running) {
        if (rejectRunning) throw std::runtime_error("Application install is already running");
        return;
    }
    std::erase_if(workers, [](const auto& worker) {
        return worker.wait_for(std::chrono::seconds::zero()) == std::future_status::ready;
    });
    workers.reserve(workers.size() + 1);
    auto job = std::make_shared<Job>();
    job->task.state = TaskState::Running;
    jobs[app.appId] = job;
    try {
        workers.push_back(std::async(std::launch::async,
            [this, app, region, job, expectedVersion] { work(app, region, job, expectedVersion); }));
    } catch (...) {
        jobs.erase(app.appId);
        throw;
    }
}
void Store::installVerified(const Catalog& catalog, const std::string& id, Region region,
                             bool consent, const std::string& expectedInstalledVersion) {
    if (!catalog_detail::verifiedIdentity(catalog))
        throw std::runtime_error("Verified catalog required for restore");
    const auto entry = std::find_if(catalog.apps.begin(), catalog.apps.end(), [&](const App& app) { return app.appId == id; });
    if (entry == catalog.apps.end() || !artifactFor(*entry, hostArch()))
        throw std::runtime_error("Application unavailable for this architecture");
    if (entry->requiresConsent && !consent)
        throw std::runtime_error("Explicit license consent required");
    if (region != Region::Auto && region != Region::China && region != Region::Global)
        throw std::runtime_error("Invalid mirror preference");
    impl->start(*entry, region, expectedInstalledVersion, true);
}
void Store::cancel(const std::string& id) {
    std::lock_guard guard(impl->mutex);
    auto found = impl->jobs.find(id);
    if (found != impl->jobs.end() && found->second->task.state == TaskState::Running)
        found->second->stop.request_stop();
}
std::map<std::string, Task> Store::tasks() const {
    std::lock_guard guard(impl->mutex);
    std::map<std::string, Task> result;
    for (auto& [id, job] : impl->jobs)
        result[id] = job->task;
    return result;
}
void Store::open(const std::string& id) {
    auto audit = spec(id);
    if (!impl->seam.linuxPlatform)
        throw std::runtime_error("Opening installed apps requires Linux / 仅支持 Linux");
    Lock guard(impl->state / "store.lock");
    const bool recovered = recover(impl->state, impl->menu);
    auto value = manifest(impl->state);
    if (recovered)
        pruneRoots(impl->state, value);
    if (!value["apps"].contains(id))
        throw std::runtime_error("Application is not installed");
    fs::path bin = fs::path(value["apps"][id]["root"].get<std::string>()) / "bin" / audit.bin;
    if (access(bin.c_str(), X_OK))
        throw std::runtime_error("Installed launcher is unavailable");
    impl->seam.execute({bin.string()}, {}, true);
}
void Store::uninstall(const std::string& id, bool clean) {
    std::lock_guard operation(impl->apiMutex);
    spec(id);
    cancel(id);
    Lock appGuard(impl->state / "locks" / (id + ".lock"));
    Lock guard(impl->state / "store.lock");
    recover(impl->state, impl->menu);
    auto next = manifest(impl->state);
    next["apps"].erase(id);
    transact(impl->state, impl->menu, next, id, nullptr, impl->seam);
    {
        std::lock_guard lock(impl->mutex);
        impl->jobs.erase(id);
    }
    if (clean)
        cleanPersonal(id);
}
} // namespace nh
