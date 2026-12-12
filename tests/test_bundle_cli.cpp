#include "../tools/bundle_cli.h"
#include "core/bundle.h"
#include "core/bundle_paths.h"
#include "core/store.h"
#include "core/store_internal.h"
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using J = nlohmann::json;
int checks{};
void check(bool ok, const char* message) {
    ++checks;
    if (!ok) throw std::runtime_error(message);
}
struct Result { int code; std::string out, error; };
Result invoke(std::vector<std::string> args, const fs::path& executable = {}) {
    std::ostringstream out, error;
    const auto code = nh::bundle_cli::run(args, out, error, executable);
    return {code, out.str(), error.str()};
}
void rejected(const std::vector<std::string>& args, const char* message) {
    const auto result = invoke(args);
    check(result.code != 0 && result.out.empty() && !result.error.empty(), message);
}
void write(const fs::path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary);
    file << bytes;
    check(bool(file), "fixture write");
}
struct Temp {
    fs::path root;
    Temp() {
        const auto* directory = getenv("MYGIT_TESTS_DIR");
        check(directory && *directory, "isolated test output required");
        auto pattern = (fs::canonical(directory) / "bundle-cli-XXXXXX").string();
        check(mkdtemp(pattern.data()) != nullptr, "mkdtemp");
        root = fs::canonical(pattern);
        for (const auto* name : {"home", "data", "cache", "config"}) fs::create_directory(root / name);
        setenv("HOME", (root / "home").c_str(), 1);
        setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
        setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
        setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
    }
    ~Temp() { std::error_code error; fs::remove_all(root, error); }
};
void executableTest(const fs::path& binary, const fs::path& root) {
    const auto output = root / "process-plan.json";
    const auto child = fork();
    check(child >= 0, "fork");
    if (child == 0) {
        FILE* file = freopen(output.c_str(), "w", stdout);
        if (!file) _exit(98);
        const auto bundle = (root / "portable.json").string();
        execl(binary.c_str(), binary.c_str(), "plan-restore", "--bundle", bundle.c_str(), nullptr);
        _exit(99);
    }
    int status{};
    check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "production Qt-free executable plan command");
    check(J::parse(nh::store_detail::read(output)).at("items").at(1).at("status") == "already_installed",
          "production executable sees exact shared installed ledger");
}
}
int main(int argc, char** argv) {
    try {
        Temp temp;
        check(invoke({"--help"}).out.find("--consent") != std::string::npos, "help documents explicit consent");
        for (const auto& args : std::vector<std::vector<std::string>>{
                 {}, {"unknown"}, {"export-bundle"}, {"plan-restore"},
                 {"export-bundle", "--output", "a", "--output", "b"},
                 {"export-bundle", "--output", "a", "--mirror", "unknown"},
                 {"restore-bundle", "--bundle", "a"},
                 {"restore-bundle", "--bundle", "a", "--apply", "--dry-run"},
                 {"restore-bundle", "--bundle", "a", "--apply", "--consent", "qq", "--consent", "qq"},
                 {"export-bundle", "--output", "a", "--public-key", "anything"},
                 {"plan-restore", "--bundle", "a", "--catalog", "anything"},
                 {"export-bundle", "--output", "a", "--apply"}})
            rejected(args, "invalid production arguments rejected");
        const auto paths = nh::productionApplicationPaths();
        check(paths.state.string().find(temp.root.string()) == 0 &&
              paths.cache.string().find(temp.root.string()) == 0 &&
              paths.preferences.string().find(temp.root.string()) == 0, "shared paths honor isolated application home");
        check(!fs::exists(paths.state), "invalid CLI arguments never open store");
        const auto invalidFile = temp.root / "invalid.json";
        write(invalidFile, "{\"schema_version\":1,\"source_path\":\"/private-secret\"}");
        rejected({"plan-restore", "--bundle", invalidFile.string()}, "invalid bundle rejected");
        check(!fs::exists(paths.state), "invalid import creates no store state");
        // Normal production trust anchor and real signed development catalog.
        // There is deliberately no catalog/test-trust flag on this command.
        const auto catalog = nh::loadCatalog(paths.catalog, paths.state);
        nh::Store shared(paths.state, paths.cache);
        fs::create_directories(paths.preferences.parent_path());
        write(paths.preferences, "[General]\nlanguage=en\nregion=1\n[mirror]\nregion=2\n");
        check(nh::savedMirrorPreference(paths.preferences) == nh::Region::China, "shared Qt INI region preference");
        const auto exported = temp.root / "empty.json";
        auto result = invoke({"export-bundle", "--output", exported.string()});
        check(result.code == 0 && result.error.empty(), "production export command");
        const auto empty = nh::loadBundle(exported);
        check(empty.appIds.empty() && empty.mirrorPreference == nh::Region::China &&
              empty.architecture == nh::bundleSourceArchitecture(), "export actual managed ledger and shared mirror");
        result = invoke({"export-bundle", "--output", (temp.root / "global.json").string(), "--mirror", "global"});
        check(result.code == 0 && J::parse(result.out).at("mirror_preference") == "global", "explicit mirror override");
        rejected({"export-bundle", "--output", exported.string()}, "export refuses existing file");
        result = invoke({"restore-bundle", "--bundle", exported.string(), "--dry-run"});
        check(result.code == 0 && J::parse(result.out).at("items").empty(), "empty dry run succeeds");
        result = invoke({"restore-bundle", "--bundle", exported.string(), "--apply"});
        check(result.code == 0 && J::parse(result.out).at("results").empty(), "empty apply is harmless");
        const auto portable = temp.root / "portable.json";
        nh::Bundle bundle{catalog.version, "stable", nh::Region::Global, 1, nh::hostArch(), {"vlc", "retired-editor"}};
        nh::saveBundle(portable, bundle);
        // Represent a previously managed newer generation, preserving the same
        // ledger schema consumed by the UI. Planning needs no executable/Nix.
        const auto managedRoot = paths.state / "roots/vlc-portable-baseline";
        const J ledger{{"schema", 2}, {"transaction", ""}, {"apps", {
            {"vlc", {{"version", "9999.0"}, {"root", managedRoot.string()}, {"recipe", "nixpkgs-attr"}}}}}};
        nh::store_detail::atomicWrite(paths.state / "installed.json", ledger.dump());
        const auto before = nh::store_detail::read(paths.state / "installed.json");
        result = invoke({"plan-restore", "--bundle", portable.string()});
        check(result.code == 0 && J::parse(result.out).at("items").at(1).at("status") == "already_installed" &&
              J::parse(result.out).at("items").at(0).at("status") == "unavailable_in_catalog", "production plan mixed available and retired IDs");
        const auto plan = result.out;
        result = invoke({"restore-bundle", "--bundle", portable.string(), "--dry-run"});
        check(result.code == 0 && result.out == plan && nh::store_detail::read(paths.state / "installed.json") == before,
              "dry run identical preview without installed state mutation");
        check(!fs::exists(paths.state / "diagnostic-history.json"), "dry run creates no operation history");
        result = invoke({"restore-bundle", "--bundle", portable.string(), "--apply"});
        check(result.code == 0 && J::parse(result.out).at("success") == true &&
              nh::store_detail::read(paths.state / "installed.json") == before, "apply preserves newer versions and skips retired IDs");
        rejected({"restore-bundle", "--bundle", portable.string(), "--dry-run", "--select", "qq"}, "selection must belong to bundle");
        rejected({"restore-bundle", "--bundle", portable.string(), "--dry-run", "--consent", "qq"}, "consent must belong to bundle");
        const auto licensed = temp.root / "licensed.json";
        bundle.appIds = {"qq", "vlc"}; nh::saveBundle(licensed, bundle);
        rejected({"restore-bundle", "--bundle", licensed.string(), "--apply"}, "licensed apply requires explicit consent before any mutation");
        check(nh::store_detail::read(paths.state / "installed.json") == before && shared.tasks().empty(), "missing consent leaves whole batch untouched");
        result = invoke({"restore-bundle", "--bundle", licensed.string(), "--apply", "--select", "vlc"});
        check(result.code == 0 && J::parse(result.out).at("success") == true, "unchecked licensed apps never install");
        // Existing installed signature failures cannot fall back to the source
        // catalog, and cannot create a ledger under a different test trust key.
        const auto staged = temp.root / "installed/share/nixharbor/catalog";
        fs::create_directories(staged);
        write(staged / "sample-catalog.json", nh::store_detail::read(paths.catalog / "sample-catalog.json"));
        write(staged / "sample-catalog.json.sig", std::string(64, 'x'));
        result = invoke({"plan-restore", "--bundle", portable.string()}, temp.root / "installed/bin/nixharbor-cli");
        check(result.code != 0 && result.out.empty() && result.error.find(temp.root.string()) == std::string::npos,
              "invalid installed catalog fails closed without path leaks");
        if (argc > 1) executableTest(fs::canonical(argv[1]), temp.root);
#ifdef NH_BUNDLE_CLI_EXECUTABLE
        else executableTest(NH_BUNDLE_CLI_EXECUTABLE, temp.root);
#endif
        std::cout << "bundle_cli: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "bundle_cli test failed: " << error.what() << '\n';
        return 1;
    }
}
