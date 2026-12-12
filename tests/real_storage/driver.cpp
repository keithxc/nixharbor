// Real production API adapter. No hooks, mock Nix, Qt or injected process runner.
#include "core/store.h"
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <utility>
#include <unistd.h>

namespace fs = std::filesystem;
using Json = nlohmann::json;
static void require(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}
static std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
static std::string env(const char* key) {
    const auto* value = std::getenv(key);
    return value ? value : "";
}
static Json cleanup(const nh::CleanupResult& r) {
    return {{"reclaimedBytes", r.reclaimedBytes}, {"removed", r.removed}, {"busy", r.busy}};
}
int main(int argc, char** argv) {
    try {
#ifndef __linux__
        throw std::runtime_error("Real storage acceptance requires Linux");
#endif
        require(argc == 3, "Use the guarded run.py, not the driver directly");
        const auto root = fs::canonical(argv[1]);
        require(root.is_absolute() && read(root / ".real-storage-owner") == root.string(), "Missing run ownership marker");
        require(env("NH_REAL_STORAGE_RUN") == root.string(), "Runner environment missing");
        for (const auto& [key, leaf] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"HOME", "home"}, {"XDG_CONFIG_HOME", "config"}, {"XDG_CACHE_HOME", "cache"},
                 {"XDG_DATA_HOME", "data"}, {"XDG_STATE_HOME", "state"}, {"TMPDIR", "tmp"},
                 {"XDG_RUNTIME_DIR", "runtime"}, {"NIX_CONF_DIR", "nix-conf"}})
            require(env(key) == (root / leaf).string(), std::string("Non-isolated ") + key);
        const auto expectedRemote = "local?root=" + (root / "store-root").string();
        require(env("NIX_REMOTE") == expectedRemote, "Private local store required");
#ifdef __linux__
        require(fs::canonical("/proc/self/exe") == root / "harness/bin/nixharbor-real-storage",
                "Driver must be staged with its private fixture recipes");
#endif
        const std::string url = argv[2];
        require(url.starts_with("http://127.0.0.1:"), "Only runner loopback payloads allowed");
        nh::Store store(root / "state/nixharbor", root / "cache/nixharbor");
        auto wait = [&](const std::string& id) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(5);
            while (std::chrono::steady_clock::now() < end) {
                auto task = store.tasks().at(id);
                if (task.state != nh::TaskState::Running) {
                    require(task.state == nh::TaskState::Installed, "Install failed: " + task.error);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            store.cancel(id);
            throw std::runtime_error("Real install exceeded five minutes");
        };
        for (std::string line; std::getline(std::cin, line);) {
            Json response;
            try {
                const auto request = Json::parse(line);
                const auto op = request.at("op").get<std::string>();
                if (op == "install" || op == "start") {
                    nh::App app;
                    app.appId = request.at("id"); app.version = request.at("version");
                    nh::Artifact artifact;
                    artifact.arch = nh::hostArch(); artifact.recipeType = "nixpkgs-attr";
                    artifact.sha256 = request.at("sha256"); artifact.size = request.at("size");
                    artifact.global = {url + "/" + app.version}; app.artifacts = {artifact};
                    store.install(app, nh::Region::Global);
                    if (op == "install") wait(app.appId);
                } else if (op == "wait") {
                    wait(request.at("id").get<std::string>());
                } else if (op == "open") {
                    const auto marker = root / "launch-marker";
                    fs::remove(marker);
                    store.open(request.at("id").get<std::string>());
                    const auto expected = request.at("id").get<std::string>() + ":" +
                                          request.at("version").get<std::string>() + "\n";
                    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                    while (read(marker) != expected && std::chrono::steady_clock::now() < end)
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    require(read(marker) == expected, "Real executable launch marker differs");
                } else if (op == "usage") {
                    const auto u = store.storageUsage();
                    response = {{"cacheBytes", u.cacheBytes}, {"previousBytes", u.previousBytes},
                                {"activeBytes", u.activeBytes},
                                {"activeClosureBytes", u.activeClosureBytes ? Json(*u.activeClosureBytes) : Json()},
                                {"previousClosureBytes", u.previousClosureBytes ? Json(*u.previousClosureBytes) : Json()}};
                } else if (op == "cache-clean") response = cleanup(store.clearDownloadCache());
                else if (op == "previous-clean") response = cleanup(store.removePreviousBackups());
                else if (op == "versions") response = {{"installed", store.installed()}, {"previous", store.previousVersions()}};
                else if (op == "task") response = {{"running", store.tasks().at(request.at("id").get<std::string>()).state == nh::TaskState::Running}};
                else if (op == "restore-rejected") {
                    bool rejected = false;
                    try { store.restorePrevious("vlc", "one"); } catch (const std::exception&) { rejected = true; }
                    require(rejected, "Cleanup still offers a usable rollback");
                } else throw std::runtime_error("Unknown command");
                response["ok"] = true;
            } catch (const std::exception& e) { response = {{"ok", false}, {"error", e.what()}}; }
            std::cout << "NH_REAL_STORAGE_JSON=" << response.dump() << std::endl;
        }
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
