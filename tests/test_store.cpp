#include "core/store_internal.h"
#include "core/catalog_internal.h"
#include <openssl/evp.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <limits>
#include <set>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace nh;
using namespace nh::store_detail;
namespace {
void check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
std::string digest(const std::string& bytes) {
    unsigned char result[32];
    unsigned size;
    EVP_Digest(bytes.data(), bytes.size(), result, &size, EVP_sha256(), nullptr);
    std::ostringstream out;
    for (auto b : result)
        out << std::hex << std::setfill('0') << std::setw(2) << unsigned(b);
    return out.str();
}
Task wait(Store& store, const std::string& id) {
    for (int i = 0; i < 500; ++i) {
        auto tasks = store.tasks();
        if (tasks.contains(id) && tasks.at(id).state != TaskState::Running)
            return tasks.at(id);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    throw std::runtime_error("Timed out waiting for store");
}
struct Fixture {
    fs::path root, artifact, state, cache, menu;
    std::atomic<int> builds{}, fetches{}, launches{};
    std::atomic<bool> failBuild{}, failTransaction{}, failAfterRename{}, block{}, badBytes{};
    std::atomic<bool> blockRoot{}, rootReady{}, failAfterRoot{}, crashAfterRoot{};
    std::atomic<bool> blockAppLock{}, appLocked{};
    std::string faultStage, crashStage;
    std::mutex mutex;
    std::vector<std::string> lastArgs, lastLaunch;
    Fixture() {
        auto* dir = getenv("MYGIT_TESTS_DIR");
        check(dir && *dir, "MYGIT_TESTS_DIR required: install tests never use host paths");
        root = fs::canonical(dir) / ("store-" + nonce());
        safeDir(root);
        for (auto name : {"home", "config", "data", "state", "cache"})
            safeDir(root / name);
        setenv("HOME", (root / "home").c_str(), 1);
        setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
        setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
        setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
        state = root / "state";
        cache = root / "cache";
        menu = root / "data/applications";
        artifact = root / "raw artifact ;$(false).deb";
        atomicWrite(artifact, "verified bytes");
        Hooks h;
        h.linuxPlatform = true;
        h.nixExecutable = [] { return "/nixharbor-test/bin/nix"; };
        h.fetch = [this](const Artifact&, Region, const fs::path&, std::stop_token stop, Progress progress) {
            ++fetches;
            while (block && !stop.stop_requested())
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            if (stop.stop_requested())
                throw std::runtime_error("Cancelled");
            if (badBytes)
                atomicWrite(artifact, "tampered bytes");
            progress(14, 14);
            return artifact;
        };
        h.execute = [this](const std::vector<std::string>& args, std::stop_token, bool detached) {
            std::unique_lock guard(mutex);
            if (detached) {
                ++launches;
                lastLaunch = args;
                return;
            }
            ++builds;
            lastArgs = args;
            atomicWrite(root / ("build-event-" + nonce()), "build");
            if (failBuild)
                throw std::runtime_error("Controlled Nix failure");
            auto it = std::find(args.begin(), args.end(), "--out-link");
            check(it != args.end(), "out-link missing");
            fs::path output = *++it;
            auto ai = std::find(args.begin(), args.end(), "appId");
            check(ai != args.end(), "fixed app ID missing");
            auto id = *++ai;
            auto target = root / ("result-" + nonce());
            safeDir(target / "bin");
            atomicWrite(target / "bin" / spec(id).bin, "test launcher");
            chmod((target / "bin" / spec(id).bin).c_str(), 0700);
            fs::create_directory_symlink(target, output);
            guard.unlock();
            rootReady = true;
            if (crashAfterRoot)
                _exit(78);
            while (blockRoot && id == "vlc")
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            if (failAfterRoot)
                throw std::runtime_error("Build failed after creating out-link");
        };
        h.checkpoint = [this](const std::string& stage) {
            if (stage == "app-locked") {
                appLocked = true;
                while (blockAppLock)
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            if (stage == crashStage)
                _exit(77);
            if (stage == faultStage)
                throw std::runtime_error("Controlled stage fault");
            if ((failTransaction && stage == "desktop-written") ||
                (failAfterRename && stage == "manifest-renamed"))
                throw std::runtime_error("Controlled transaction fault");
        };
        setTestHooks(h);
    }
    App app(std::string id = "vlc", std::string version = "1") {
        Artifact a;
        a.arch = hostArch();
        a.recipeType = "nixpkgs-attr";
        a.size = 14;
        a.sha256 = digest("verified bytes");
        a.global = {"https://example.invalid/recipe"};
        App result;
        result.appId = id;
        result.version = version;
        result.artifacts = {a};
        return result;
    }
    ~Fixture() {
        setTestHooks({});
    }
};
#include "test_store_history.h"
#include "test_store_storage_closure.h"
#include "test_store_storage.h"
#include "test_store_diagnostics.h"
} // namespace
int main() {
    try {
        Fixture f;
        {
            Store store(f.state, f.cache);
            f.block = true;
            auto app = f.app();
            store.install(app, Region::Global);
            for (int i = 0; i < 20; ++i)
                store.install(app, Region::Global);
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            check(f.fetches == 1, "same-app task not deduplicated");
            store.cancel("vlc");
            check(wait(store, "vlc").state == TaskState::Cancelled, "cancel not observed");
            check(store.installed().empty(), "cancel committed state");
            f.block = false;
            store.install(app, Region::Global);
            auto outcome = wait(store, "vlc");
            if (outcome.state != TaskState::Installed)
                throw std::runtime_error("Install: " + outcome.error);
            check(f.builds == 1, "cancelled build ran");
            check(store.installed().at("vlc") == "1", "installed version missing");
            auto originalRoot = manifest(f.state).at("apps").at("vlc").at("root").get<std::string>();
            check(f.lastArgs == std::vector<std::string>{"/nixharbor-test/bin/nix",
                                                         "--extra-experimental-features",
                                                         "nix-command flakes",
                                                         "build",
                                                         "--out-link",
                                                         originalRoot,
                                                         "--file",
                                                         (recipeDir() / "nixpkgs-attr.nix").string(),
                                                         "--argstr",
                                                         "revision",
                                                         revision(),
                                                         "--argstr",
                                                         "appId",
                                                         "vlc",
                                                         "--argstr",
                                                         "system",
                                                         hostArch(),
                                                         "--argstr",
                                                         "sha256",
                                                         digest("verified bytes"),
                                                         "--argstr",
                                                         "source",
                                                         f.artifact.string()},
                  "Nix argv changed or shell introduced");
            auto oldDesktop = read(f.menu / "nixharbor-vlc.desktop");
            auto oldManifest = read(f.state / "installed.json");
            store.open("vlc");
            check(f.launches == 1 && f.lastLaunch.size() == 1, "launch not captured");
            check(f.lastLaunch.front().ends_with("/bin/vlc"), "launcher differs from audited binary");
            check(oldDesktop.find("video/mp4;") != std::string::npos, "VLC file association missing");
            check(oldDesktop.find("Exec=\"") != std::string::npos, "desktop exec not quoted");
            f.failBuild = true;
            store.install(f.app("vlc", "2"), Region::China);
            check(wait(store, "vlc").state == TaskState::Paused, "build failure not paused");
            check(std::find(f.lastArgs.begin(), f.lastArgs.end(), "extra-substituters") != f.lastArgs.end(),
                  "Regional cache missing");
            check(read(f.state / "installed.json") == oldManifest, "failed update changed manifest");
            check(read(f.menu / "nixharbor-vlc.desktop") == oldDesktop, "failed update changed desktop");
            f.failBuild = false;
            f.failTransaction = true;
            store.install(f.app("vlc", "2"), Region::Global);
            check(wait(store, "vlc").state == TaskState::Paused, "transaction fault not paused");
            check(read(f.state / "installed.json") == oldManifest, "transaction failed to preserve manifest");
            check(read(f.menu / "nixharbor-vlc.desktop") == oldDesktop,
                  "transaction failed to roll back desktop");
            check(fs::is_symlink(fs::symlink_status(originalRoot)),
                  "failed update released previous GC root");
            store.open("vlc");
            f.failTransaction = false;
            store.install(f.app("vlc", "2"), Region::Global);
            check(wait(store, "vlc").state == TaskState::Installed, "retry failed");
            check(store.installed().at("vlc") == "2", "retry version missing");
            check(fs::is_symlink(fs::symlink_status(originalRoot)) &&
                      store.previousVersions().at("vlc") == "1",
                  "successful update lost previous GC root");
            auto secondRoot = manifest(f.state).at("apps").at("vlc").at("root").get<std::string>();
            f.failAfterRename = true;
            store.install(f.app("vlc", "3"), Region::Global);
            check(wait(store, "vlc").state == TaskState::Installed, "committed task not installed");
            auto committedRoot = manifest(f.state).at("apps").at("vlc").at("root").get<std::string>();
            check(store.installed().at("vlc") == "3" && fs::is_directory(committedRoot),
                  "post-rename fault removed committed root");
            check(fs::is_symlink(fs::symlink_status(secondRoot)) &&
                      store.previousVersions().at("vlc") == "2" &&
                      !fs::exists(fs::symlink_status(originalRoot)),
                  "post-rename recovery did not retain exactly one previous root");
            store.open("vlc");
            f.failAfterRename = false;
            auto missingRoot = manifest(f.state)["apps"]["vlc"]["root"].get<std::string>();
            fs::remove(missingRoot);
            int repairBuilds = f.builds;
            store.install(f.app("vlc", "3"), Region::Global);
            check(wait(store, "vlc").state == TaskState::Installed && f.builds == repairBuilds + 1,
                  "missing installation did not repair");
            int before = f.builds;
            auto injection = f.app("vlc;touch injected");
            store.install(injection, Region::Global);
            check(wait(store, injection.appId).state == TaskState::Paused, "injection ID accepted");
            injection = f.app("qq");
            injection.artifacts[0].recipeType = "verified-deb-wrap;sh";
            store.install(injection, Region::Global);
            check(wait(store, "qq").state == TaskState::Paused, "injection recipe accepted");
            check(f.builds == before, "injection reached executor");
            auto nulVersion = f.app("vlc", std::string("bad\0version", 11));
            store.install(nulVersion, Region::Global);
            check(wait(store, "vlc").state == TaskState::Paused && f.builds == before,
                  "NUL version accepted");
            f.badBytes = true;
            store.install(f.app("qq"), Region::Global);
            check(wait(store, "qq").state == TaskState::Paused, "actual digest mismatch accepted");
            check(f.builds == before, "tampered artifact reached executor");
            f.badBytes = false;
            atomicWrite(f.artifact, "verified bytes");
            for (auto type : {"verified-deb-wrap", "verified-appimage-wrap"}) {
                auto vendor = f.app("qq", type);
                vendor.artifacts[0].recipeType = type;
                store.install(vendor, Region::China);
                check(wait(store, "qq").state == TaskState::Installed, "allowlisted wrapper rejected");
                check(std::find(f.lastArgs.begin(), f.lastArgs.end(),
                                std::string(NH_RECIPES_DIR) + "/" + type + ".nix") != f.lastArgs.end(),
                      "wrapper path incorrect");
            }
            safeDir(f.root / "config/vlc");
            atomicWrite(f.root / "config/vlc/personal", "keep");
            store.uninstall("vlc");
            check(read(f.root / "config/vlc/personal") == "keep", "default uninstall deleted data");
            check(!store.installed().contains("vlc"), "uninstall retained manifest entry");
            check(!fs::exists(f.menu / "nixharbor-vlc.desktop"), "uninstall retained desktop entry");
            store.uninstall("vlc", true);
            check(!fs::exists(f.root / "config/vlc"), "explicit cleanup ignored");
        }
        // Two instances reload manifest under the cross-process file lock, avoiding lost updates.
        {
            Store a(f.state, f.cache), b(f.state, f.cache);
            a.install(f.app("gimp"), Region::Auto);
            b.install(f.app("inkscape"), Region::Auto);
            check(wait(a, "gimp").state == TaskState::Installed, "concurrent gimp install failed");
            check(wait(b, "inkscape").state == TaskState::Installed, "concurrent inkscape install failed");
            check(a.installed().contains("gimp") && a.installed().contains("inkscape"),
                  "concurrent update lost manifest entry");
            int before = f.builds;
            a.install(f.app("alacritty"), Region::Auto);
            b.install(f.app("alacritty"), Region::Auto);
            const auto first = wait(a, "alacritty"), second = wait(b, "alacritty");
            if (first.state != TaskState::Installed || second.state != TaskState::Installed)
                throw std::runtime_error("Cross-instance dedup: first=" + first.error + "; second=" + second.error);
            check(f.builds == before + 1, "duplicate build across instances");
        }
        // Actual independent processes contend on flock, not on the in-process mutex.
        {
            auto countBuilds = [&] {
                int count = 0;
                for (const auto& item : fs::directory_iterator(f.root))
                    if (item.path().filename().string().starts_with("build-event-"))
                        ++count;
                return count;
            };
            int before = countBuilds();
            pid_t children[2];
            for (auto& child : children) {
                child = fork();
                check(child >= 0, "fork failed");
                if (!child) {
                    try {
                        Store store(f.state, f.cache);
                        store.install(f.app("alacritty", "process-update"), Region::Auto);
                        auto outcome = wait(store, "alacritty");
                        _exit(outcome.state == TaskState::Installed ? 0 : 2);
                    } catch (...) {
                        _exit(3);
                    }
                }
            }
            for (auto child : children) {
                int result;
                check(waitpid(child, &result, 0) == child, "child wait failed");
                check(WIFEXITED(result) && WEXITSTATUS(result) == 0, "cross-process install failed");
            }
            check(countBuilds() == before + 1, "cross-process duplicate build");
        }
        // Simulated crash between desktop and manifest writes is recovered on construction.
        {
            auto current = manifest(f.state);
            auto old = read(f.menu / "nixharbor-gimp.desktop");
            atomicWrite(f.state / "transaction.json",
                        Json{{"id", "gimp"}, {"transaction", "uncommitted"}, {"desktop", old}}.dump());
            atomicWrite(f.menu / "nixharbor-gimp.desktop", "broken update");
            Store recovered(f.state, f.cache);
            check(read(f.menu / "nixharbor-gimp.desktop") == old, "crash recovery did not restore desktop");
            check(manifest(f.state) == current, "crash recovery changed committed state");
        }
        // A crash after committing the manifest must preserve its desktop/root,
        // and finish the durable release of the previous version's root.
        {
            const auto current = manifest(f.state);
            auto retired = f.state / "roots/gimp-retired";
            fs::create_directory_symlink(f.root, retired);
            const auto desktop = read(f.menu / "nixharbor-gimp.desktop");
            atomicWrite(f.state / "transaction.json", Json{{"id", "gimp"},
                                                           {"transaction", current.at("transaction")},
                                                           {"desktop", "obsolete"},
                                                           {"previousRoot", retired.string()}}
                                                          .dump());
            Store recovered(f.state, f.cache);
            check(!fs::exists(fs::symlink_status(retired)), "committed recovery retained retired GC root");
            check(read(f.menu / "nixharbor-gimp.desktop") == desktop,
                  "committed recovery rolled back desktop");
            check(manifest(f.state) == current, "committed recovery changed manifest");
            check(fs::exists(f.root), "root retirement followed symlink");
        }
        // Symlinked personal data is rejected, with external content preserved.
        {
            safeDir(f.root / "outside");
            atomicWrite(f.root / "outside/keep", "safe");
            fs::create_directory_symlink(f.root / "outside", f.root / "config/vlc");
            Store store(f.state, f.cache);
            bool rejected = false;
            try {
                store.uninstall("vlc", true);
            } catch (...) {
                rejected = true;
            }
            check(rejected && read(f.root / "outside/keep") == "safe", "cleanup followed symlink");
        }
        // Resolve ordinary symlinked HOME/XDG/state ancestors once, while managed
        // app data symlinks above remain rejected for explicit cleanup.
        {
            fs::create_directory_symlink(f.root / "home", f.root / "home-link");
            fs::create_directory_symlink(f.root / "data", f.root / "data-link");
            fs::create_directory_symlink(f.state, f.root / "state-link");
            setenv("HOME", (f.root / "home-link").c_str(), 1);
            setenv("XDG_DATA_HOME", (f.root / "data-link").c_str(), 1);
            Store store(f.root / "state-link", f.cache);
            check(store.installed().contains("gimp"), "symlinked state/home not resolved");
            store.install(f.app("gimp", "symlink-update"), Region::Auto);
            check(wait(store, "gimp").state == TaskState::Installed,
                  "install through symlinked directory failed");
            check(fs::path(manifest(f.state).at("apps").at("gimp").at("root").get<std::string>())
                          .parent_path() == f.state / "roots",
                  "symlinked state escaped canonical root boundary");
            store.open("gimp");
        }
#ifndef __linux__
        {
            setTestHooks({});
            Store unsupported(f.root / "unsupported-state", f.root / "unsupported-cache");
            unsupported.install(f.app(), Region::Auto);
            auto task = wait(unsupported, "vlc");
            check(task.state == TaskState::Paused && task.error.find("Linux") != std::string::npos,
                  "unsupported platform feedback missing");
        }
#endif
        storeHistoryTests();
        storeStorageTests();
        storeDiagnosticsTests();
        std::cout << "Store tests passed; mock executor only; " << f.root << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
