#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace nh {
enum class Region { Auto, China, Global };
struct Artifact {
    std::string arch, recipeType, sha256;
    std::uint64_t size{};
    std::vector<std::string> cn, global;
};
struct App {
    std::string appId, nameEn, nameZh, publisher, version, category, license;
    std::string redistribution, lastVerifiedDate;
    std::vector<std::string> aliases;
    bool requiresConsent{};
    std::vector<Artifact> artifacts;
};
struct Catalog {
    std::uint64_t version{};
    std::vector<App> apps;
};
// Uses the embedded trust anchor. Verify and validate before advancing state.
Catalog loadCatalog(const std::filesystem::path& dataDir, const std::filesystem::path& stateDir);
bool matches(const App&, const std::string& query, const std::string& category = {});
const Artifact* artifactFor(const App&, const std::string& arch);
std::string hostArch();
} // namespace nh
