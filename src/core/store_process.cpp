#include "store_internal.h"
#include <openssl/evp.h>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#ifndef NH_RECIPES_DIR
#define NH_RECIPES_DIR ""
#endif
#ifndef NH_NIXPKGS_REV
#define NH_NIXPKGS_REV ""
#endif
namespace nh::store_detail {
static std::mutex hooksMutex;
static Hooks testHooks;
static std::string nixExecutable() {
    // These normal NixOS/profile paths are symlinks; access follows them.
    for (const auto* p : {"/run/current-system/sw/bin/nix", "/nix/var/nix/profiles/default/bin/nix"})
        if (access(p, X_OK) == 0)
            return p;
    throw std::runtime_error("Nix is unavailable; installation requires Linux with Nix");
}
void setTestHooks(Hooks h) {
    std::lock_guard guard(hooksMutex);
    testHooks = std::move(h);
}
Hooks hooks() {
    std::lock_guard guard(hooksMutex);
    Hooks result = testHooks;
    if (!result.fetch)
        result.fetch = download;
    if (!result.execute)
        result.execute = run;
    if (!result.nixExecutable)
        result.nixExecutable = nixExecutable;
#ifdef __linux__
    result.linuxPlatform = true;
#endif
    return result;
}
Spec spec(const std::string& id) {
    static const std::map<std::string, Spec> allowed{{"vlc", {"vlc", "VLC"}},
                                                     {"wechat", {"wechat", "WeChat"}},
                                                     {"qq", {"qq", "QQ"}},
                                                     {"gimp", {"gimp", "GIMP"}},
                                                     {"inkscape", {"inkscape", "Inkscape"}},
                                                     {"alacritty", {"alacritty", "Alacritty"}}};
    auto found = allowed.find(id);
    if (found == allowed.end())
        throw std::runtime_error("Unsupported application ID");
    return found->second;
}
std::string revision() {
    std::string rev = NH_NIXPKGS_REV;
    if (rev.size() != 40 || rev.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::runtime_error("Immutable Nixpkgs revision missing from this build");
    return rev;
}
fs::path recipeDir() {
    // Installed binaries resolve relative to themselves; build-tree fallback is explicit.
    fs::path executable;
#ifdef __linux__
    std::error_code ec;
    executable = fs::read_symlink("/proc/self/exe", ec);
#endif
    if (!executable.empty()) {
        auto installed = executable.parent_path().parent_path() / "share/nixharbor/recipes";
        if (fs::is_regular_file(installed / "verified-deb-wrap.nix"))
            return installed;
    }
    fs::path compiled = NH_RECIPES_DIR;
    if (!compiled.is_absolute() || !fs::is_directory(compiled))
        throw std::runtime_error("Audited recipe resources unavailable");
    return compiled;
}
void verify(const fs::path& file, const Artifact& a) {
    if (a.sha256.size() != 64 || a.sha256.find_first_not_of("0123456789abcdef") != std::string::npos ||
        !a.size || !fs::is_regular_file(file) || fs::file_size(file) != a.size)
        throw std::runtime_error("Artifact size or digest metadata mismatch");
    std::ifstream in(file, std::ios::binary);
    auto* ctx = EVP_MD_CTX_new();
    if (!ctx)
        throw std::runtime_error("SHA-256 allocation failed");
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> owner(ctx, EVP_MD_CTX_free);
    if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("SHA-256 init failed");
    std::array<char, 65536> buf;
    while (in) {
        in.read(buf.data(), buf.size());
        if (EVP_DigestUpdate(ctx, buf.data(), in.gcount()) != 1)
            throw std::runtime_error("SHA-256 update failed");
    }
    if (!in.eof())
        throw std::runtime_error("Artifact read failed");
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned length{};
    if (EVP_DigestFinal_ex(ctx, digest, &length) != 1)
        throw std::runtime_error("SHA-256 failed");
    std::ostringstream hex;
    for (unsigned i = 0; i < length; ++i)
        hex << std::hex << std::setw(2) << std::setfill('0') << unsigned(digest[i]);
    if (hex.str() != a.sha256)
        throw std::runtime_error("Artifact SHA-256 mismatch");
}
void run(const std::vector<std::string>& args, std::stop_token stop, bool detached) {
    if (args.empty() || !fs::path(args.front()).is_absolute())
        throw std::runtime_error("Executable must be absolute");
    if (stop.stop_requested())
        throw std::runtime_error("Cancelled");
    std::vector<char*> argv;
    for (const auto& arg : args) {
        if (arg.find('\0') != std::string::npos)
            throw std::runtime_error("NUL in argument");
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);
    pid_t pid{};
    int rc = posix_spawn(&pid, args.front().c_str(), nullptr, &attr, argv.data(), environ);
    posix_spawnattr_destroy(&attr);
    if (rc)
        throw std::runtime_error("Could not start executable: " + std::to_string(rc));
    if (detached) {
        // Reap without blocking the UI or treating normal long-running apps as installs.
        std::thread([pid] {
            int s;
            while (waitpid(pid, &s, 0) < 0 && errno == EINTR) {
            }
        }).detach();
        return;
    }
    int status{};
    bool killed = false;
    for (;;) {
        auto result = waitpid(pid, &status, WNOHANG);
        if (result == pid)
            break;
        if (result < 0 && errno != EINTR)
            throw std::runtime_error("waitpid failed");
        if (stop.stop_requested() && !killed) {
            kill(-pid, SIGKILL);
            killed = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (killed || stop.stop_requested())
        throw std::runtime_error("Cancelled");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        throw std::runtime_error("Build failed; previous installation preserved");
}
} // namespace nh::store_detail
