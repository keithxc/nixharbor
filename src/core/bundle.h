#pragma once
#include "catalog.h"
#include <optional>

namespace nh {
// Portable intent only. Catalog payloads, roots, URLs, versions and personal
// settings are deliberately absent; the destination's verified catalog wins.
struct Bundle {
    std::uint64_t catalogVersion{};
    std::string track{"stable"};
    Region mirrorPreference{Region::Auto};
    std::int64_t exportedAt{};
    std::optional<std::string> architecture;
    std::vector<std::string> appIds;
};
enum class RestoreStatus { Install, AlreadyInstalled, UpgradeAvailable, UnavailableInCatalog };
struct RestoreItem {
    std::string appId;
    RestoreStatus status{};
    std::string installedVersion, catalogVersion;
    bool requiresConsent{};
    std::string warning;
};
struct RestorePlan {
    std::vector<RestoreItem> items;
    std::vector<std::string> warnings;
    std::uint64_t catalogVersion{};
    Region mirrorPreference{Region::Auto};
};
std::string bundleSourceArchitecture();
Bundle makeBundle(const Catalog&, const std::map<std::string, std::string>& installed,
                  Region, std::int64_t timestamp, const std::string& arch = bundleSourceArchitecture());
std::string serializeBundle(const Bundle&);
Bundle parseBundle(const std::string&);
Bundle loadBundle(const std::filesystem::path&);
// Creates a new file, refuses existing files and unsafe special files.
void saveBundle(const std::filesystem::path&, const Bundle&);
RestorePlan planRestore(const Bundle&, const Catalog&, const std::map<std::string, std::string>& installed,
                        const std::string& arch = hostArch());
const char* restoreStatusName(RestoreStatus);
std::string serializeRestorePlan(const RestorePlan&);
// Numeric release versions, dates and prereleases. Unknown ordering is
// deliberately ineligible for upgrade; never guess and risk a downgrade.
std::optional<int> compareReleaseVersions(const std::string&, const std::string&);
} // namespace nh
