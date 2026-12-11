#include "catalog_tool.h"

#include <cerrno>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace nh::catalog_tool::io {
namespace {
namespace fs = std::filesystem;
void require(bool ok, const char* reason) {
    if (!ok)
        throw std::runtime_error(reason);
}
struct Fd {
    int n;
    explicit Fd(int fd) : n(fd) { require(n >= 0, "cannot open file/directory"); }
    ~Fd() { close(n); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
// Walk directory descriptors, so ancestors cannot redirect an output via symlinks.
int parent(const fs::path& path, bool secret) {
    require(!path.empty() && path.has_filename() && path.filename() != "." && path.filename() != "..",
            "invalid file path");
    const auto absolute = fs::absolute(path);
    int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    require(fd >= 0, "cannot open root directory");
    try {
        bool repository = false;
        for (const auto& part : absolute.parent_path().relative_path()) {
            require(part != "..", "parent traversal rejected");
            if (part == ".")
                continue;
            int next = openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            require(next >= 0, "unsafe or missing path ancestor");
            close(fd);
            fd = next;
            struct stat git{};
            if (fstatat(fd, ".git", &git, AT_SYMLINK_NOFOLLOW) == 0)
                repository = true;
        }
        if (secret) {
            struct stat st{};
            require(!repository, "private keys must remain outside Git repositories");
            require(fstat(fd, &st) == 0 && st.st_uid == geteuid() && (st.st_mode & 0077) == 0,
                    "private key parent must be owned by current user with mode 0700");
        }
        return fd;
    } catch (...) {
        close(fd);
        throw;
    }
}
void missing(int dir, const fs::path& filename) {
    struct stat st{};
    require(fstatat(dir, filename.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0 && errno == ENOENT,
            "output exists or cannot be inspected; refusing overwrite");
}
} // namespace
std::string read(const fs::path& path, std::size_t limit, bool secret) {
    Fd dir(parent(path, secret));
    Fd fd(openat(dir.n, path.filename().c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    struct stat st{};
    require(fstat(fd.n, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 &&
                static_cast<std::uint64_t>(st.st_size) <= limit,
            "input must be a bounded regular file");
    if (secret)
        require(st.st_uid == geteuid() && st.st_nlink == 1 && (st.st_mode & 0077) == 0,
                "private key must be owned by current user, mode 0600, with one hard link");
    std::string bytes;
    char buffer[8192];
    for (;;) {
        auto n = ::read(fd.n, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR)
            continue;
        require(n >= 0, "input read failed");
        if (!n)
            break;
        require(bytes.size() + static_cast<std::size_t>(n) <= limit, "input too large");
        bytes.append(buffer, static_cast<std::size_t>(n));
    }
    return bytes;
}
void checkOutput(const fs::path& path, bool secret) {
    Fd dir(parent(path, secret));
    missing(dir.n, path.filename());
}
void writeNew(const fs::path& path, const std::string& bytes, bool secret) {
    Fd dir(parent(path, secret));
    Fd fd(openat(dir.n, path.filename().c_str(),
                 O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, secret ? 0600 : 0644));
    try {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            auto n = ::write(fd.n, bytes.data() + offset, bytes.size() - offset);
            if (n < 0 && errno == EINTR)
                continue;
            require(n > 0, "output write failed");
            offset += static_cast<std::size_t>(n);
        }
        require(fsync(fd.n) == 0 && fsync(dir.n) == 0, "output fsync failed");
    } catch (...) {
        unlinkat(dir.n, path.filename().c_str(), 0);
        throw;
    }
}
} // namespace nh::catalog_tool::io
