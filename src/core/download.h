#pragma once

#include "catalog.h"
#include <functional>
#include <stop_token>

namespace nh {
using Progress = std::function<void(std::uint64_t, std::uint64_t)>;
struct Probe {
    std::string url;
    bool reachable{};
    long milliseconds{};
    double bytesPerSecond{};
};
// Returns only a file checked against the signed exact size and digest.
// Interruption/failure throws and leaves any usable partial in cache.
std::filesystem::path download(const Artifact&, Region, const std::filesystem::path& cache,
                               std::stop_token stop, Progress progress = {});
std::vector<Probe> probeMirrors(const Artifact&, Region, std::stop_token);
} // namespace nh
