#include "store_internal.h"
#include "storage_internal.h"
#include <fcntl.h>
#include <set>

namespace nh::store_detail {
void pruneRoots(const fs::path& state, const Json& current, const std::string& lockedId) {
    validateManifest(state, current);
    safeDir(state / "roots");
    safeDir(state / "locks");
    std::set<std::string> referenced;
    for (const auto& [id, entry] : current.at("apps").items()) {
        referenced.insert(entry.at("root").get<std::string>());
        if (entry.contains("previous"))
            referenced.insert(entry.at("previous").at("root").get<std::string>());
    }
    // Scan once, and open app locks only for apps with orphan candidates.
    std::map<std::string, std::vector<fs::path>> candidates;
    for (const auto& item : fs::directory_iterator(state / "roots")) {
        if (referenced.contains(item.path().string()) || !fs::is_symlink(item.symlink_status()))
            continue;
        for (const auto& [id, audit] : specs())
            if (rootPath(state, id, item.path().string())) {
                candidates[id].push_back(item.path());
                break;
            }
    }
    // The caller owns store.lock. Never block on app locks in this order: a
    // live builder holds app.lock and may itself be waiting for store.lock.
    storage_detail::Directory rootsDirectory(state / "roots");
    bool removed = false;
    for (const auto& [id, paths] : candidates) {
        std::unique_ptr<Lock> appLock;
        if (id != lockedId) {
            appLock = std::make_unique<Lock>(state / "locks" / (id + ".lock"), std::stop_token{}, false);
            if (appLock->fd < 0)
                continue;
        }
        for (const auto& path : paths) {
            if (fs::is_symlink(fs::symlink_status(path))) {
                // Unlink the root only, never traverse its Nix output.
                storage_detail::rootBytes(rootsDirectory, path);
                storage_detail::Entry entry{path.filename().string(), {}};
                if (fstatat(rootsDirectory.fd, entry.name.c_str(), &entry.stat, AT_SYMLINK_NOFOLLOW))
                    throw std::runtime_error("Cannot inspect orphan root");
                removed = storage_detail::unlinkEntry(rootsDirectory, entry) || removed;
            }
        }
    }
    if (removed)
        syncDir(state / "roots");
}
} // namespace nh::store_detail
