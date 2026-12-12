#pragma once

#include "download.h"
#include <memory>
#include <optional>

namespace nh {
struct MirrorCheck {
    std::string appId;
    Region region;
    std::vector<Probe> results;
};
enum class TaskState { Running, Installed, Paused, Cancelled };
struct Task {
    TaskState state{};
    std::uint64_t done{}, total{};
    std::string error;
};
struct StorageUsage {
    // Payload files; previous root links; active links plus the complete manifest.
    std::uint64_t cacheBytes{}, previousBytes{}, activeBytes{};
    // NAR bytes, not physical disk usage; previous excludes the active closure.
    std::optional<std::uint64_t> activeClosureBytes, previousClosureBytes;
};
struct CleanupResult {
    // Net logical bytes freed; removed/busy payload files or previous root links.
    std::uint64_t reclaimedBytes{}, removed{}, busy{};
};
class Store {
  public:
    Store(std::filesystem::path stateDir, std::filesystem::path cacheDir);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    // appId -> installed version, including apps removed from the latest catalog.
    std::map<std::string, std::string> installed() const;
    // Portable, allowlisted JSON; no paths, mirror addresses or raw errors.
    std::string diagnostics(const Catalog&, const std::optional<MirrorCheck>&, const ProbeHistory& history = {}) const;
    // One retained prior version per app; restoring consumes it without creating redo history.
    std::map<std::string, std::string> previousVersions() const;
    void restorePrevious(const std::string& id, const std::string& expectedVersion = {});
    StorageUsage storageUsage() const;
    CleanupResult clearDownloadCache();
    CleanupResult removePreviousBackups();
    void install(const App&, Region);
    // Exact preview baseline: empty means the app was absent. Authenticated
    // catalog and explicit consent are checked before queueing; the baseline
    // and downgrade protection are checked while holding the application lock.
    void installVerified(const Catalog&, const std::string& id, Region, bool consent = false,
                         const std::string& expectedInstalledVersion = {});
    void cancel(const std::string&);
    std::map<std::string, Task> tasks() const;
    void open(const std::string&);
    void uninstall(const std::string&, bool cleanPersonalData = false);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace nh
