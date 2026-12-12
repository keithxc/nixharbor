#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nh {
namespace catalog_detail { struct Verification; }
enum class Region { Auto, China, Global };
struct Artifact {
    std::string arch, recipeType, sha256;
    std::uint64_t size{};
    std::vector<std::string> cn, global;
    bool operator==(const Artifact&) const = default;
};
struct App {
    std::string appId, nameEn, nameZh, publisher, version, category, license;
    std::string redistribution, lastVerifiedDate;
    std::vector<std::string> aliases;
    bool requiresConsent{};
    std::vector<Artifact> artifacts;
    // Optional display/search metadata; absent in earlier signed v1 catalogs.
    std::string summary, summaryEn, summaryZh;
    std::vector<std::string> keywords;
    bool operator==(const App&) const = default;
};
struct Catalog {
    std::uint64_t version{};
    std::vector<App> apps;
    // Preserve ordinary positional initialization after adding the private receipt.
    Catalog() = default;
    Catalog(std::uint64_t v, std::vector<App> a = {}) : version(v), apps(std::move(a)) {}

  private:
    // Immutable receipt exists only after authenticated loading. Public field
    // edits invalidate the receipt when diagnostics compares its snapshot.
    std::shared_ptr<const catalog_detail::Verification> verification_;
    friend struct catalog_detail::Verification;
};
// Uses the embedded trust anchor. Verify and validate before advancing state.
Catalog loadCatalog(const std::filesystem::path& dataDir, const std::filesystem::path& stateDir);
bool matches(const App&, const std::string& query, const std::string& category = {});
const Artifact* artifactFor(const App&, const std::string& arch);
std::string hostArch();
} // namespace nh
