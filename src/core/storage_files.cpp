#include "storage_internal.h"
#include "filesystem_internal.h"
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <unistd.h>

namespace nh::storage_detail {
Directory::Directory(const fs::path& path) : fd(-1) {
    fd = file_detail::openDirectory(path);
    struct stat st{};
    if (fstat(fd, &st) || st.st_uid != geteuid() || (st.st_mode & 0022)) {
        close(fd);
        fd = -1;
        throw std::runtime_error("Unsafe managed storage directory");
    }
}
Directory::~Directory() { if (fd >= 0) close(fd); }
void add(std::uint64_t& total, std::uint64_t bytes) {
    if (bytes > std::numeric_limits<std::uint64_t>::max() - total)
        throw std::runtime_error("Storage size overflow");
    total += bytes;
}
static bool payloadName(const std::string& name) {
    return (name.size() == 69 && (name.ends_with(".blob") || name.ends_with(".part"))) &&
           name.substr(0, 64).find_first_not_of("0123456789abcdef") == std::string::npos;
}
std::vector<Entry> cacheEntries(const Directory& directory) {
    // Open a fresh description, so repeated enumerations never share a directory offset.
    const int raw = openat(directory.fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* stream = raw >= 0 ? fdopendir(raw) : nullptr;
    if (!stream) {
        if (raw >= 0) close(raw);
        throw std::runtime_error("Cannot enumerate managed cache");
    }
    std::vector<Entry> entries;
    try {
        unsigned scanned{};
        for (;;) {
            errno = 0;
            auto* item = readdir(stream);
            if (!item) {
                if (errno) throw std::runtime_error("Cannot enumerate managed cache");
                break;
            }
            if (++scanned > 16384)
                throw std::runtime_error("Managed cache entry limit exceeded");
            std::string name = item->d_name;
            if (!payloadName(name)) continue;
            Entry e{name, {}};
            if (fstatat(directory.fd, name.c_str(), &e.stat, AT_SYMLINK_NOFOLLOW)) {
                if (errno == ENOENT) continue;
                throw std::runtime_error("Cannot inspect managed cache");
            }
            if (!S_ISREG(e.stat.st_mode) || e.stat.st_nlink != 1 || e.stat.st_size < 0 ||
                e.stat.st_uid != geteuid() || (e.stat.st_mode & 0022))
                throw std::runtime_error("Unsafe managed cache payload");
            entries.push_back(e);
        }
        closedir(stream);
        return entries;
    } catch (...) { closedir(stream); throw; }
}
std::uint64_t rootBytes(const Directory& roots, const fs::path& root) {
    struct stat st{};
    if (fstatat(roots.fd, root.filename().c_str(), &st, AT_SYMLINK_NOFOLLOW)) {
        if (errno == ENOENT) return 0;
        throw std::runtime_error("Cannot inspect managed root");
    }
    if (!S_ISLNK(st.st_mode) || st.st_uid != geteuid() || st.st_nlink != 1 || st.st_size < 0)
        throw std::runtime_error("Unsafe managed root");
    return static_cast<std::uint64_t>(st.st_size);
}
bool unlinkEntry(const Directory& directory, const Entry& entry) {
    struct stat now{};
    if (fstatat(directory.fd, entry.name.c_str(), &now, AT_SYMLINK_NOFOLLOW)) {
        if (errno == ENOENT) return false;
        throw std::runtime_error("Cannot inspect cleanup candidate");
    }
    if (now.st_dev != entry.stat.st_dev || now.st_ino != entry.stat.st_ino ||
        now.st_size != entry.stat.st_size || now.st_mode != entry.stat.st_mode ||
        now.st_nlink != 1 || now.st_uid != geteuid())
        throw std::runtime_error("Cleanup candidate changed");
    if (unlinkat(directory.fd, entry.name.c_str(), 0))
        throw std::runtime_error("Cannot remove managed payload or root");
    return true;
}
} // namespace nh::storage_detail
