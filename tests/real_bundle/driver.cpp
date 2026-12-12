// Source-profile adapter only. Bundle export/plan/apply use the production CLI.
#include "core/store.h"
#include "core/bundle_paths.h"
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>
namespace fs = std::filesystem;
using Json = nlohmann::json;
static void require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }
static std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
static std::string env(const char* key) { const auto* v = std::getenv(key); return v ? v : ""; }
int main(int argc, char** argv) {
    try {
#ifndef __linux__
        throw std::runtime_error("Real bundle acceptance requires Linux");
#endif
        require(argc == 4, "Use the guarded run.py");
        const auto root = fs::canonical(argv[1]);
        require(read(root / ".real-bundle-owner") == root.string(), "Missing ownership marker");
        require(env("NH_REAL_BUNDLE_RUN") == root.string(), "Runner environment missing");
        const std::string profileName = argv[2];
        require(profileName == "source" || profileName == "restore", "Invalid profile");
        const auto profile = root / profileName;
        for (const auto& [key, leaf] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"HOME", "home"}, {"XDG_CONFIG_HOME", "config"}, {"XDG_CACHE_HOME", "cache"},
                 {"XDG_DATA_HOME", "data"}, {"XDG_STATE_HOME", "state"}, {"TMPDIR", "tmp"},
                 {"XDG_RUNTIME_DIR", "runtime"}, {"NIX_CONF_DIR", "nix-conf"}})
            require(env(key) == (profile / leaf).string(), std::string("Non-isolated ") + key);
        require(env("NIX_REMOTE") == "local?root=" + (root / "store-root").string(), "Private store required");
#ifdef __linux__
        require(fs::canonical("/proc/self/exe") == root / "harness/bin/nixharbor-real-bundle", "Unstaged driver");
#endif
        const auto paths = nh::productionApplicationPaths();
        require(paths.state == profile / "data/NixHarbor/NixHarbor" &&
                paths.cache == profile / "cache/NixHarbor/NixHarbor", "Unexpected production paths");
        auto catalog = nh::loadCatalog(paths.catalog, paths.state);
        nh::Store store(paths.state, paths.cache);
        if (std::string(argv[3]) == "install") {
            require(profileName == "source" && store.installed().empty(), "Source profile must start clean");
            for (const auto* id : {"alacritty", "vlc"}) {
                store.installVerified(catalog, id, nh::Region::Global, false, {});
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(8);
                for (;;) {
                    const auto tasks = store.tasks();
                    require(tasks.contains(id), "Install task missing");
                    const auto& task = tasks.at(id);
                    if (task.state != nh::TaskState::Running) {
                        require(task.state == nh::TaskState::Installed, "Real source install failed: " + task.error);
                        break;
                    }
                    if (std::chrono::steady_clock::now() >= deadline) {
                        store.cancel(id);
                        throw std::runtime_error("Real source install timed out");
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
        } else require(std::string(argv[3]) == "versions", "Unknown operation");
        std::cout << Json{{"installed", store.installed()}, {"previous", store.previousVersions()}}.dump() << '\n';
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
