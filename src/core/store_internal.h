#pragma once
#include "store.h"
#include <nlohmann/json.hpp>
#include <mutex>
#include <thread>
#include <future>

namespace nh::store_detail {
namespace fs = std::filesystem;
using Json = nlohmann::json;
struct Spec {
    std::string bin, name;
};
Spec spec(const std::string&);
const std::map<std::string, Spec>& specs();
struct Hooks {
    std::function<fs::path(const Artifact&, Region, const fs::path&, std::stop_token, Progress)> fetch;
    std::function<void(const std::vector<std::string>&, std::stop_token, bool)> execute;
    std::function<std::string()> nixExecutable;
    // Tests override platform detection and worker/transaction checkpoints.
    bool linuxPlatform{};
    std::function<void(const std::string&)> checkpoint;
};
// Internal injection seam. Set before constructing Store; each Store takes a snapshot.
void setTestHooks(Hooks);
Hooks hooks();
void run(const std::vector<std::string>&, std::stop_token, bool detached);
void verify(const fs::path&, const Artifact&);
fs::path recipeDir();
std::string revision();
std::string nonce();
void safeDir(const fs::path&);
fs::path resolveDir(const fs::path&);
void atomicWrite(const fs::path&, const std::string&, const std::function<void()>& afterRename = {});
std::string read(const fs::path&);
Json parseState(const std::string&);
void syncDir(const fs::path&);
struct Lock {
    int fd{-1};
    Lock(const fs::path&, std::stop_token = {}, bool wait = true, bool shared = false);
    ~Lock();
    Lock(const Lock&) = delete;
};
Json manifest(const fs::path&);
void validateManifest(const fs::path&, const Json&);
bool rootPath(const fs::path&, const std::string&, const Json&);
void pruneRoots(const fs::path&, const Json&, const std::string& lockedId = {});
// Caller holds store.lock. Returns true only when a journal was recovered.
bool recover(const fs::path&, const fs::path&);
void transact(const fs::path& state, const fs::path& menu, Json next, const std::string& id,
              const std::string* desktop, const Hooks&, const char* operation = "install");
// recentEvents/recordEvent require store.lock; recordFailure acquires it.
// Recording is best effort and never changes the transaction result.
Json safeVersion(const Json&);
Json event(const std::string& id, const char* operation, const char* outcome, const Json& version);
Json recentEvents(const fs::path&);
void recordEvent(const fs::path&, const std::string& transaction, const Json&) noexcept;
void recordFailure(const fs::path&, const std::string& id, const std::string& version, bool cancelled) noexcept;
std::string desktopEntry(const std::string&, const fs::path&);
fs::path menuDir();
void cleanPersonal(const std::string&);
} // namespace nh::store_detail

namespace nh {
struct Store::Impl {
    struct Job {
        Task task;
        std::stop_source stop;
    };
    store_detail::fs::path state, cache, menu;
    store_detail::Hooks seam;
    bool stateCleanupAllowed{}, cacheCleanupAllowed{};
    mutable std::mutex mutex;
    std::mutex apiMutex;
    std::map<std::string, std::shared_ptr<Job>> jobs;
    std::vector<std::future<void>> workers;
    Impl(store_detail::fs::path, store_detail::fs::path);
    ~Impl();
    void work(App, Region, std::shared_ptr<Job>, std::optional<std::string> expectedVersion = {});
    void start(App, Region, std::optional<std::string> expectedVersion, bool rejectRunning);
    void status(const std::shared_ptr<Job>&, TaskState, const std::string& = {});
};
} // namespace nh
