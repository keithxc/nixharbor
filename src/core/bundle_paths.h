#pragma once
#include "catalog.h"

namespace nh {
struct ApplicationPaths {
    std::filesystem::path state, cache, preferences, catalog;
};
// Mirrors QStandardPaths with organization/application NixHarbor/NixHarbor.
// Both entry points use this resolver so migrating via CLI sees the GUI ledger.
ApplicationPaths productionApplicationPaths(const std::filesystem::path& executable = {});
Region savedMirrorPreference(const std::filesystem::path& preferences);
} // namespace nh
