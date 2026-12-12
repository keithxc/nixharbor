#include "storage_internal.h"
#include "filesystem_internal.h"
#include <array>
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;

namespace nh::storage_detail {
using store_detail::Json;
namespace {
using Clock = std::chrono::steady_clock;
bool storePath(const std::string& value) {
    const fs::path p(value);
    if (value.find('\0') != std::string::npos || p.parent_path() != "/nix/store" ||
        p.lexically_normal() != p) return false;
    auto name = p.filename().string();
    return name.size() > 33 && name.size() <= 211 && name[32] == '-' &&
           name.substr(0, 32).find_first_not_of("0123456789abcdfghijklmnpqrsvwxyz") == std::string::npos &&
           name.substr(33).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+._?=-") == std::string::npos;
}
std::string capture(const std::vector<std::string>& args, Clock::time_point deadline) {
    int pipes[2];
    if (pipe(pipes)) throw std::runtime_error("Cannot open Nix accounting pipe");
    for (int fd : pipes) fcntl(fd, F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipes[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&actions, pipes[0]);
    posix_spawn_file_actions_addclose(&actions, pipes[1]);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);
    std::vector<char*> argv;
    for (const auto& a : args) {
        if (a.find('\0') != std::string::npos) throw std::runtime_error("Invalid Nix accounting argument");
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);
    pid_t pid{};
    const int rc = posix_spawn(&pid, args.front().c_str(), &actions, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    close(pipes[1]);
    if (rc) { close(pipes[0]); throw std::runtime_error("Nix accounting unavailable"); }
    fcntl(pipes[0], F_SETFL, O_NONBLOCK);
    int status{};
    bool reaped{}, eof{};
    std::string bytes;
    try {
        while (!reaped || !eof) {
            if (Clock::now() >= deadline) throw std::runtime_error("Nix accounting time limit");
            std::array<char, 32768> buffer;
            for (;;) {
                auto n = read(pipes[0], buffer.data(), buffer.size());
                if (n > 0) {
                    if (bytes.size() + n > 8 * 1024 * 1024) throw std::runtime_error("Nix accounting output limit");
                    bytes.append(buffer.data(), n);
                } else {
                    if (!n) eof = true;
                    else if (errno != EAGAIN && errno != EINTR) throw std::runtime_error("Nix accounting read failed");
                    break;
                }
                if (Clock::now() >= deadline) throw std::runtime_error("Nix accounting time limit");
            }
            if (!reaped) {
                const auto result = waitpid(pid, &status, WNOHANG);
                if (result == pid) reaped = true;
                else if (result < 0 && errno != EINTR) throw std::runtime_error("Nix accounting wait failed");
            }
            if (!reaped || !eof) {
                pollfd fd{pipes[0], POLLIN, 0};
                poll(&fd, 1, 10);
            }
        }
        close(pipes[0]);
        pipes[0] = -1;
        if (!WIFEXITED(status) || WEXITSTATUS(status)) throw std::runtime_error("Nix accounting failed");
        return bytes;
    } catch (...) {
        if (!reaped) kill(-pid, SIGKILL);
        if (!reaped) while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        if (pipes[0] >= 0) close(pipes[0]);
        throw;
    }
}
using Paths = std::map<std::string, std::uint64_t>;
Paths query(const std::vector<std::string>& roots, const std::string& nix, Clock::time_point deadline) {
    if (roots.empty()) return {};
    std::vector<std::string> args{nix, "--extra-experimental-features", "nix-command", "--offline", "path-info", "--json", "--recursive", "--"};
    args.insert(args.end(), roots.begin(), roots.end());
    const auto bytes = capture(args, deadline);
    const auto value = store_detail::parseState(bytes);
    Paths paths;
    auto entry = [&](const std::string& path, const Json& item) {
        if (!storePath(path) || !item.is_object() || !item.contains("narSize") ||
            !item.at("narSize").is_number_unsigned() || paths.size() >= 32768)
            throw std::runtime_error("Invalid Nix accounting response");
        const auto size = item.at("narSize").get<std::uint64_t>();
        if (!paths.emplace(path, size).second) throw std::runtime_error("Duplicate Nix accounting path");
    };
    if (value.is_array()) {
        for (const auto& item : value) entry(item.at("path").get<std::string>(), item);
    } else if (value.is_object()) {
        for (const auto& [path, item] : value.items()) entry(path, item);
    } else throw std::runtime_error("Invalid Nix accounting response");
    for (const auto& root : roots)
        if (!paths.contains(root)) throw std::runtime_error("Nix accounting omitted root");
    return paths;
}
} // namespace
std::pair<std::optional<std::uint64_t>, std::optional<std::uint64_t>>
closureUsage(const Json& manifest, const store_detail::Hooks& hooks) {
    if (manifest.at("apps").empty()) return {0, 0};
    const bool hasPrevious = std::any_of(manifest.at("apps").begin(), manifest.at("apps").end(),
        [](const Json& entry) { return entry.contains("previous"); });
    const std::pair<std::optional<std::uint64_t>, std::optional<std::uint64_t>> unavailable{
        std::nullopt, hasPrevious ? std::nullopt : std::optional<std::uint64_t>(0)};
    if (!hooks.linuxPlatform) return unavailable;
    try {
        const auto nix = hooks.nixExecutable();
        if (!fs::path(nix).is_absolute() || nix.find('\0') != std::string::npos) return unavailable;
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        std::vector<std::string> active, previous;
        std::optional<fs::path> physicalStore;
        bool checkedStore{};
        auto append = [&](std::vector<std::string>& paths, const Json& entry) {
            const auto link = fs::read_symlink(entry.at("root").get<std::string>());
            std::string logical = link.string();
            if (!storePath(logical)) {
                // Relocated stores require Nix itself to identify the physical boundary.
                // No filesystem tree is walked to estimate a closure.
                if (!checkedStore) {
                    checkedStore = true;
                    const auto info = store_detail::parseState(capture({nix, "--extra-experimental-features",
                        "nix-command", "--offline", "store", "info", "--json"}, deadline));
                    const auto url = info.at("url").get<std::string>();
                    const std::string prefix = url.starts_with("local://?root=") ? "local://?root=" : "local?root=";
                    if (url.starts_with(prefix) && url.find('&') == std::string::npos &&
                        url.find('%') == std::string::npos) {
                        const fs::path root = url.substr(prefix.size());
                        if (root.is_absolute() && root.lexically_normal() == root && fs::canonical(root) == root)
                            physicalStore = root / "nix/store";
                    }
                    if (physicalStore) {
                        const int fd = file_detail::openDirectory(*physicalStore);
                        close(fd);
                    }
                }
                if (!physicalStore || link.parent_path() != *physicalStore || link.lexically_normal() != link)
                    throw std::runtime_error("Unmeasurable Nix root");
                logical = (fs::path("/nix/store") / link.filename()).string();
                if (!storePath(logical)) throw std::runtime_error("Invalid relocated Nix root");
            }
            if (std::find(paths.begin(), paths.end(), logical) == paths.end()) paths.push_back(logical);
        };
        for (const auto& [id, entry] : manifest.at("apps").items()) {
            append(active, entry);
            if (entry.contains("previous")) append(previous, entry.at("previous"));
        }
        const auto current = query(active, nix, deadline), prior = query(previous, nix, deadline);
        std::uint64_t a{}, p{};
        for (const auto& [path, size] : current) add(a, size);
        for (const auto& [path, size] : prior) {
            if (const auto it = current.find(path); it != current.end()) {
                if (it->second != size) throw std::runtime_error("Nix accounting changed during query");
            } else add(p, size);
        }
        return {a, p};
    } catch (...) { return unavailable; }
}
} // namespace nh::storage_detail
