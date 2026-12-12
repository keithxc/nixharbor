#include "storage_internal.h"
#include "filesystem_internal.h"
#include <fcntl.h>
#include <algorithm>
#include <cerrno>
#include <unistd.h>

namespace nh {
using namespace store_detail;
StorageUsage Store::storageUsage() const {
    StorageUsage result;
    // Store state lock stabilizes managed roots throughout bounded closure queries.
    Lock guard(impl->state / "store.lock");
    recover(impl->state, impl->menu);
    const auto value = manifest(impl->state);
    storage_detail::Directory cache(impl->cache), roots(impl->state / "roots");
    for (const auto& entry : storage_detail::cacheEntries(cache))
        storage_detail::add(result.cacheBytes, entry.stat.st_size);
    if (fs::exists(impl->state / "installed.json"))
        result.activeBytes = read(impl->state / "installed.json").size();
    for (const auto& [id, entry] : value.at("apps").items()) {
        storage_detail::add(result.activeBytes, storage_detail::rootBytes(roots, entry.at("root").get<std::string>()));
        if (entry.contains("previous"))
            storage_detail::add(result.previousBytes, storage_detail::rootBytes(roots, entry.at("previous").at("root").get<std::string>()));
    }
    auto closures = storage_detail::closureUsage(value, impl->seam);
    result.activeClosureBytes = closures.first;
    result.previousClosureBytes = closures.second;
    return result;
}
CleanupResult Store::clearDownloadCache() {
    if (!impl->cacheCleanupAllowed)
        throw std::runtime_error("Refusing cleanup through symlinked cache boundary");
    CleanupResult result;
    storage_detail::Directory directory(impl->cache);
    // Preflight all managed candidates before deleting any. Unrelated names stay untouched.
    const auto entries = storage_detail::cacheEntries(directory);
    std::map<std::string, std::vector<storage_detail::Entry>> digests;
    for (const auto& entry : entries) digests[entry.name.substr(0, 64)].push_back(entry);
    for (const auto& [digest, files] : digests) {
        // Lease then transfer lock is the same order as install/download; never wait.
        Lock lease(impl->cache / (digest + ".use.lock"), {}, false);
        if (lease.fd < 0) { result.busy += files.size(); continue; }
        Lock transfer(impl->cache / (digest + ".lock"), {}, false);
        if (transfer.fd < 0) { result.busy += files.size(); continue; }
        // Inspect both names under locks; a completed transfer may have renamed part to blob.
        for (const auto* suffix : {".blob", ".part"}) {
            storage_detail::Entry entry{digest + suffix, {}};
            if (fstatat(directory.fd, entry.name.c_str(), &entry.stat, AT_SYMLINK_NOFOLLOW)) {
                if (errno == ENOENT) continue;
                throw std::runtime_error("Cannot inspect managed cache payload");
            }
            if (!S_ISREG(entry.stat.st_mode) || entry.stat.st_nlink != 1 || entry.stat.st_size < 0 ||
                entry.stat.st_uid != geteuid() || (entry.stat.st_mode & 0022))
                throw std::runtime_error("Unsafe managed cache payload");
            if (storage_detail::unlinkEntry(directory, entry)) {
                storage_detail::add(result.reclaimedBytes, entry.stat.st_size);
                ++result.removed;
            }
        }
    }
    if (result.removed && fsync(directory.fd))
        throw std::runtime_error("Cache cleanup sync failed");
    return result;
}
CleanupResult Store::removePreviousBackups() {
    std::lock_guard operation(impl->apiMutex);
    if (!impl->stateCleanupAllowed)
        throw std::runtime_error("Refusing cleanup through symlinked state boundary");
    CleanupResult result;
    Lock guard(impl->state / "store.lock");
    storage_detail::Directory state(impl->state);
    for (const auto* name : {"installed.json", "transaction.json"}) {
        struct stat metadata{};
        if (fstatat(state.fd, name, &metadata, AT_SYMLINK_NOFOLLOW)) {
            if (errno == ENOENT) continue;
            throw std::runtime_error("Cannot inspect cleanup metadata");
        }
        if (!S_ISREG(metadata.st_mode) || metadata.st_nlink != 1 || metadata.st_uid != geteuid() ||
            (metadata.st_mode & 0022))
            throw std::runtime_error("Unsafe cleanup metadata ownership or permissions");
    }
    recover(impl->state, impl->menu);
    auto next = manifest(impl->state);
    storage_detail::Directory roots(impl->state / "roots");
    std::vector<std::unique_ptr<Lock>> locks;
    std::vector<storage_detail::Entry> entries;
    bool changed{};
    for (auto& [id, entry] : next.at("apps").items()) {
        if (!entry.contains("previous")) continue;
        auto lock = std::make_unique<Lock>(impl->state / "locks" / (id + ".lock"), std::stop_token{}, false);
        if (lock->fd < 0) { ++result.busy; continue; }
        const fs::path path = entry.at("previous").at("root").get<std::string>();
        storage_detail::rootBytes(roots, path); // Validate before committing any change.
        storage_detail::Entry item{path.filename().string(), {}};
        if (!fstatat(roots.fd, item.name.c_str(), &item.stat, AT_SYMLINK_NOFOLLOW))
            entries.push_back(item);
        else if (errno != ENOENT)
            throw std::runtime_error("Cannot inspect previous root");
        locks.push_back(std::move(lock));
        entry.erase("previous");
        changed = true;
    }
    if (!changed) return result;
    const auto before = read(impl->state / "installed.json").size();
    // This metadata-only commit leaves launchers/active entries and transaction ID intact.
    // A crash afterward leaves orphan links, safely collected at Store construction.
    validateManifest(impl->state, next);
    const auto bytes = next.dump(2);
    atomicWrite(impl->state / "installed.json", bytes, [&] {
        if (impl->seam.checkpoint) impl->seam.checkpoint("storage-manifest-renamed");
    });
    if (before > bytes.size()) result.reclaimedBytes = before - bytes.size();
    for (const auto& entry : entries) {
        if (storage_detail::unlinkEntry(roots, entry)) {
            storage_detail::add(result.reclaimedBytes, entry.stat.st_size);
            ++result.removed;
        }
    }
    // Imported compact manifests can grow when rewritten; report only net freed logical bytes.
    const auto manifestGrowth = bytes.size() > before ? bytes.size() - before : 0;
    result.reclaimedBytes -= std::min(result.reclaimedBytes, static_cast<std::uint64_t>(manifestGrowth));
    if (result.removed && fsync(roots.fd))
        throw std::runtime_error("Previous-root cleanup sync failed");
    return result;
}
} // namespace nh
