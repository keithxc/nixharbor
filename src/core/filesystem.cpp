#include "filesystem_internal.h"
#include <cerrno>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace nh::file_detail {
namespace fs = std::filesystem;
int openDirectory(const fs::path& path) {
    if (!path.is_absolute() || path.lexically_normal() != path || path.string().find('\0') != std::string::npos)
        throw std::runtime_error("Unsafe managed directory");
    int fd = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        throw std::runtime_error("Cannot open filesystem root");
    for (const auto& component : path.relative_path()) {
        const int next = ::openat(fd, component.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        ::close(fd);
        if (next < 0)
            throw std::runtime_error("Unsafe managed directory component");
        fd = next;
    }
    return fd;
}
int openFile(const fs::path& path, int flags, unsigned mode) {
    if (path.filename().empty() || path.string().find('\0') != std::string::npos)
        throw std::runtime_error("Unsafe managed file path");
    const int parent = openDirectory(path.parent_path());
    int fd;
    unsigned retries = 0;
    do {
        fd = ::openat(parent, path.filename().c_str(), flags | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, mode);
        // Concurrent creation on APFS can transiently report ENOENT even with
        // O_CREAT. The parent is pinned; retry only creation, with a fixed cap.
    } while (fd < 0 && errno == ENOENT && (flags & O_CREAT) && ++retries < 3);
    const int error = errno;
    ::close(parent);
    errno = error;
    return fd;
}
void validateFd(int fd) {
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1)
        throw std::runtime_error("Managed file must be regular with one link");
}
void plainFile(const fs::path& path) {
    struct stat st{};
    if (lstat(path.c_str(), &st)) {
        if (errno == ENOENT)
            return;
        throw std::runtime_error("Cannot inspect managed file");
    }
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1)
        throw std::runtime_error("Unsafe managed file: " + path.string());
}
void ownedDirectory(const fs::path& path) {
    const int fd = openDirectory(path);
    struct stat st{};
    const bool valid = !fstat(fd, &st) && st.st_uid == geteuid() && !(st.st_mode & 0022);
    close(fd);
    if (!valid)
        throw std::runtime_error("Managed directory ownership or permissions are unsafe");
}
void directories(const fs::path& path) {
    if (!path.is_absolute() || path == path.root_path() || path.lexically_normal() != path ||
        path.string().find('\0') != std::string::npos)
        throw std::runtime_error("Unsafe managed directory");
    fs::path part;
    for (const auto& component : path) {
        part /= component;
        const auto status = fs::symlink_status(part);
        if (fs::exists(status) && !fs::is_directory(status))
            throw std::runtime_error("Unsafe managed directory component");
        if (!fs::exists(status) && mkdir(part.c_str(), 0700) && errno != EEXIST)
            throw std::runtime_error("Cannot create managed directory");
        if (!fs::is_directory(fs::symlink_status(part)))
            throw std::runtime_error("Unsafe managed directory component");
    }
}
std::string read(const fs::path& path, std::size_t limit) {
    const int fd = openFile(path, O_RDONLY);
    if (fd < 0)
        throw std::runtime_error("Cannot read managed file");
    try {
        validateFd(fd);
        struct stat st{};
        if (fstat(fd, &st) || st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > limit)
            throw std::runtime_error("Managed file size limit exceeded");
        std::string bytes;
        char buffer[8192];
        for (;;) {
            auto n = ::read(fd, buffer, sizeof(buffer));
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0)
                throw std::runtime_error("Managed file read failed");
            if (!n)
                break;
            if (static_cast<std::size_t>(n) > limit - bytes.size())
                throw std::runtime_error("Managed file size limit exceeded");
            bytes.append(buffer, static_cast<std::size_t>(n));
        }
        close(fd);
        return bytes;
    } catch (...) {
        close(fd);
        throw;
    }
}
} // namespace nh::file_detail
