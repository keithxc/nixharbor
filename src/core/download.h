#pragma once

#include "catalog.h"
#include <functional>
#include <optional>
#include <stop_token>

namespace nh {
using Progress = std::function<void(std::uint64_t, std::uint64_t)>;
struct Probe {
    std::string url;
    bool reachable{};
    long milliseconds{};
    double bytesPerSecond{};
};
struct ProbeHistory {
    std::int64_t completedAt{};
    std::optional<Region> recommended;
};
// Compare valid request targets, ignoring host case, default ports and fragments.
bool sameProbeEndpoint(const std::string&, const std::string&);
// Suggest only a measured regional advantage. Shared/tied/failed sources have no winner.
std::optional<Region> recommendRegion(const Artifact&, const std::vector<Probe>&);
// Returns only a file checked against the signed exact size and digest.
// Interruption/failure throws and leaves any usable partial in cache.
std::filesystem::path download(const Artifact&, Region, const std::filesystem::path& cache,
                               std::stop_token stop, Progress progress = {});
// Concurrently sample both regions within one bounded deadline; cancellation throws.
std::vector<Probe> probeMirrors(const Artifact&, Region, std::stop_token);
} // namespace nh
