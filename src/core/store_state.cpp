#include "store_internal.h"
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
namespace nh::store_detail {
std::string nonce() {
    static std::atomic<unsigned long> serial{};
    return std::to_string(getpid()) + "-" +
           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
           std::to_string(serial++);
}
void safeDir(const fs::path& path) {
    if (!path.is_absolute() || path.lexically_normal() != path || path == path.root_path())
        throw std::runtime_error("Unsafe state directory");
    fs::path part;
    for (const auto& component : path) {
        part /= component;
        auto s = fs::symlink_status(part);
        if (fs::is_symlink(s))
            throw std::runtime_error("Symlink directory refused: " + part.string());
        if (fs::exists(s) && !fs::is_directory(s))
            throw std::runtime_error("Not a directory: " + part.string());
        if (!fs::exists(s) && ::mkdir(part.c_str(), 0700) != 0 && errno != EEXIST)
            throw std::system_error(errno, std::generic_category(), "Creating " + part.string());
    }
}
fs::path resolveDir(const fs::path& path) {
    if (!path.is_absolute() || path.lexically_normal() != path || path == path.root_path())
        throw std::runtime_error("Unsafe state directory");
    // HOME/XDG directories and macOS /var may legitimately be symlinked.
    // Resolve the configured boundary once; all managed children stay strict.
    return fs::weakly_canonical(path);
}
void syncDir(const fs::path& dir) {
    int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        throw std::runtime_error("Directory open failed");
    int rc = fsync(fd);
    close(fd);
    if (rc)
        throw std::runtime_error("Directory fsync failed");
}
void atomicWrite(const fs::path& path, const std::string& bytes, const std::function<void()>& afterRename) {
    safeDir(path.parent_path());
    auto temp = path.string() + ".tmp-" + nonce();
    int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        throw std::runtime_error("Cannot create atomic state file");
    try {
        size_t offset{};
        while (offset < bytes.size()) {
            auto n = write(fd, bytes.data() + offset, bytes.size() - offset);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                throw std::runtime_error("State write failed");
            offset += size_t(n);
        }
        if (fsync(fd))
            throw std::runtime_error("State fsync failed");
        close(fd);
        fd = -1;
        fs::rename(temp, path);
        if (afterRename)
            afterRename();
        syncDir(path.parent_path());
    } catch (...) {
        if (fd >= 0)
            close(fd);
        fs::remove(temp);
        throw;
    }
}
std::string read(const fs::path& path) {
    if (fs::is_symlink(fs::symlink_status(path)))
        throw std::runtime_error("Symlink state file refused");
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("Cannot read state file");
    return {std::istreambuf_iterator<char>(in), {}};
}
Lock::Lock(const fs::path& path, std::stop_token stop) {
    fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        throw std::runtime_error("Cannot open store lock");
    while (flock(fd, LOCK_EX | LOCK_NB)) {
        if ((errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) || stop.stop_requested()) {
            close(fd);
            fd = -1;
            throw std::runtime_error("Cancelled or lock unavailable");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}
Lock::~Lock() {
    if (fd >= 0) {
        flock(fd, LOCK_UN);
        close(fd);
    }
}
Json manifest(const fs::path& state) {
    if (!fs::exists(state / "installed.json"))
        return Json{{"schema", 1}, {"transaction", ""}, {"apps", Json::object()}};
    auto value = Json::parse(read(state / "installed.json"));
    if (value.at("schema") != 1 || !value.at("apps").is_object())
        throw std::runtime_error("Invalid installed manifest");
    for (auto& [id, entry] : value.at("apps").items()) {
        spec(id);
        const std::string root = entry.at("root").get<std::string>();
        auto path = fs::path(root);
        if (path.parent_path() != state / "roots" || path.filename().string().find(id + "-") != 0 ||
            path.lexically_normal() != path || !entry.at("version").is_string())
            throw std::runtime_error("Invalid installed root");
    }
    return value;
}
static fs::path desktopPath(const fs::path& menu, const std::string& id) {
    spec(id);
    return menu / ("nixharbor-" + id + ".desktop");
}
static void releasePreviousRoot(const fs::path& state, const Json& journal, const Json& current) {
    if (!journal.contains("previousRoot") || journal.at("previousRoot").is_null())
        return;
    auto id = journal.at("id").get<std::string>();
    auto root = fs::path(journal.at("previousRoot").get<std::string>());
    if (root.parent_path() != state / "roots" || root.lexically_normal() != root ||
        !root.filename().string().starts_with(id + "-"))
        throw std::runtime_error("Invalid retired root");
    // Keep the manifest alive while iterating its items; never iterate a temporary.
    for (const auto& [app, entry] : current.at("apps").items())
        if (entry.at("root") == root.string())
            return;
    if (fs::is_symlink(fs::symlink_status(root)))
        fs::remove(root);
    syncDir(state / "roots");
}
void recover(const fs::path& state, const fs::path& menu) {
    auto file = state / "transaction.json";
    if (!fs::exists(file))
        return;
    auto journal = Json::parse(read(file));
    const auto id = journal.at("id").get<std::string>();
    auto target = desktopPath(menu, id);
    const auto current = manifest(state);
    if (current.at("transaction") != journal.at("transaction")) {
        if (journal.at("desktop").is_null()) {
            fs::remove(target);
            syncDir(menu);
        } else
            atomicWrite(target, journal.at("desktop").get<std::string>());
    } else {
        // A manifest rename may have succeeded before fsync failed. Make it
        // durable before releasing the old GC root or deleting the journal.
        syncDir(state);
        releasePreviousRoot(state, journal, current);
    }
    fs::remove(file);
    syncDir(state);
}
void transact(const fs::path& state, const fs::path& menu, Json next, const std::string& id,
              const std::string* desktop, const Hooks& seam) {
    recover(state, menu);
    auto target = desktopPath(menu, id);
    std::string tx = nonce();
    Json journal{{"id", id}, {"transaction", tx}, {"desktop", nullptr}};
    const auto previous = manifest(state);
    if (previous.at("apps").contains(id))
        journal["previousRoot"] = previous.at("apps").at(id).at("root");
    if (fs::exists(target))
        journal["desktop"] = read(target);
    atomicWrite(state / "transaction.json", journal.dump());
    try {
        if (desktop)
            atomicWrite(target, *desktop);
        else {
            fs::remove(target);
            syncDir(menu);
        }
        if (seam.checkpoint)
            seam.checkpoint("desktop-written");
        next["transaction"] = tx;
        atomicWrite(state / "installed.json", next.dump(2), [&] {
            if (seam.checkpoint)
                seam.checkpoint("manifest-renamed");
        });
        if (seam.checkpoint)
            seam.checkpoint("manifest-written");
    } catch (...) {
        try {
            recover(state, menu);
        } catch (...) {
        } // Leave journal/root for retry on I/O failure.
        throw;
    }
    recover(state, menu);
}
static fs::path envDir(const char* key, const fs::path& fallback) {
    auto* value = getenv(key);
    auto p = value && *value ? fs::path(value) : fallback;
    if (!p.is_absolute())
        throw std::runtime_error("XDG path must be absolute");
    return p.lexically_normal();
}
static fs::path home() {
    auto* h = getenv("HOME");
    if (!h || !*h || !fs::path(h).is_absolute() || fs::path(h) == "/")
        throw std::runtime_error("HOME unavailable");
    return fs::path(h).lexically_normal();
}
fs::path menuDir() {
    return resolveDir(envDir("XDG_DATA_HOME", home() / ".local/share") / "applications");
}
std::string desktopEntry(const std::string& id, const fs::path& root) {
    auto s = spec(id);
    std::string command = (root / "bin" / s.bin).string(), escaped;
    for (char c : command) {
        if (c == '\n' || c == '\r' || c == '\0')
            throw std::runtime_error("Invalid launcher path");
        if (c == '%')
            escaped += "%%";
        else {
            if (c == '"' || c == '`' || c == '$' || c == '\\')
                escaped += "\\";
            escaped += c;
        }
    }
    auto entry = "[Desktop Entry]\nType=Application\nName=" + s.name + "\nExec=\"" + escaped +
                 "\" %U\nTerminal=false\n";
    if (id == "vlc")
        return entry + "Categories=AudioVideo;Player;\nMimeType=video/mp4;video/webm;video/x-matroska;audio/"
                       "mpeg;audio/ogg;\n";
    return entry + "Categories=Utility;\n";
}
void cleanPersonal(const std::string& id) {
    spec(id);
    // Only known config/cache names, never Documents, downloads, or arbitrary catalog paths.
    static const std::map<std::string, std::string> names{
        {"vlc", "vlc"},   {"wechat", "WeChat"},     {"qq", "QQ"},
        {"gimp", "GIMP"}, {"inkscape", "inkscape"}, {"alacritty", "alacritty"}};
    for (auto base :
         {envDir("XDG_CONFIG_HOME", home() / ".config"), envDir("XDG_CACHE_HOME", home() / ".cache")}) {
        base = resolveDir(base);
        safeDir(base);
        auto target = base / names.at(id);
        if (fs::is_symlink(fs::symlink_status(target)))
            throw std::runtime_error("Personal-data symlink refused");
        fs::remove_all(target);
        syncDir(base);
    }
}
} // namespace nh::store_detail
