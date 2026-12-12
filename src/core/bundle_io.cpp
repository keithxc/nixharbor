#include "bundle.h"
#include "filesystem_internal.h"
#include "store_internal.h"
#include <cerrno>
#include <fcntl.h>
#include <cstdio>
#include <stdexcept>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#include <sys/syscall.h>
#endif

namespace nh {
namespace {
std::filesystem::path checkedPath(const std::filesystem::path& input) {
    if (input.empty() || input.filename().empty() || input.string().find('\0') != std::string::npos)
        throw std::runtime_error("Invalid bundle file path");
    for (const auto& part : input)
        if (part == "..") throw std::runtime_error("Invalid bundle file path");
    const auto absolute = std::filesystem::absolute(input).lexically_normal();
    // Resolve only the configured directory boundary. The selected file must
    // remain a plain single-link file and is opened without following links.
    return std::filesystem::canonical(absolute.parent_path()) / absolute.filename();
}
int publishNew(int parent, const std::string& temporary, const std::filesystem::path& name) {
#ifdef __APPLE__
    return ::renameatx_np(parent, temporary.c_str(), parent, name.c_str(), RENAME_EXCL);
#elif defined(__linux__)
    return static_cast<int>(::syscall(SYS_renameat2, parent, temporary.c_str(), parent, name.c_str(), RENAME_NOREPLACE));
#else
    errno = ENOTSUP;
    return -1;
#endif
}
}
Bundle loadBundle(const std::filesystem::path& input) {
    try { return parseBundle(file_detail::read(checkedPath(input), 1024 * 1024)); }
    catch (...) { throw std::runtime_error("Could not read application bundle"); }
}
void saveBundle(const std::filesystem::path& input, const Bundle& bundle) {
    const auto bytes = serializeBundle(bundle);
    int fd = -1;
    int parent = -1;
    std::string temporary;
    bool ownsTemporary = false;
    try {
        const auto path = checkedPath(input);
        parent = file_detail::openDirectory(path.parent_path());
        temporary = ".nixharbor-bundle-tmp-" + store_detail::nonce();
        fd = ::openat(parent, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) throw std::runtime_error("Cannot create bundle");
        ownsTemporary = true;
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto count = ::write(fd, bytes.data() + offset, bytes.size() - offset);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) throw std::runtime_error("Cannot write bundle");
            offset += static_cast<std::size_t>(count);
        }
        if (::fsync(fd)) throw std::runtime_error("Cannot sync bundle");
        ::close(fd); fd = -1;
        // No-replace rename publication is atomic, including after a crash.
        // The destination is never visible before its complete bytes are synced.
        if (publishNew(parent, temporary, path.filename()))
            throw std::runtime_error("Cannot publish bundle");
        temporary.clear();
        if (::fsync(parent)) throw std::runtime_error("Cannot sync bundle directory");
        ::close(parent); parent = -1;
    } catch (...) {
        if (fd >= 0) ::close(fd);
        if (parent >= 0) {
            if (ownsTemporary && !temporary.empty()) ::unlinkat(parent, temporary.c_str(), 0);
            ::close(parent);
        }
        throw std::runtime_error("Could not save application bundle; choose a new file");
    }
}
} // namespace nh
