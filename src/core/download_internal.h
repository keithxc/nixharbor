#pragma once

#include "download.h"
#include <curl/curl.h>
#include <memory>
#include <optional>

namespace nh::download_detail {
// Fixed, bounded per-attempt limits; internal options permit deterministic local tests.
struct Limits {
    long connectMs{5000};
    long transferMs{120000};
    long probeMs{2500};
    unsigned attempts{3};
};
struct DiskBudget {
    std::uint64_t remaining{}, deficit{};
};
DiskBudget diskBudget(std::uint64_t size, std::uint64_t partial, std::uint64_t available);
std::string diskDeficitMessage(std::uint64_t bytes);
std::string digestFile(const std::filesystem::path&, std::stop_token = {});
bool safeUrl(const std::string&);
struct Response {
    CURLcode code{CURLE_OK};
    long status{}, milliseconds{};
    std::uint64_t bytes{};
    double speed{};
    bool invalidRange{}, oversized{};
    std::string location, error;
};
Response transfer(const std::string&, const std::filesystem::path&, std::uint64_t offset, std::uint64_t size,
                  bool probe, std::stop_token, const Progress&, const Limits&);
std::vector<std::string> mirrors(const Artifact&, Region);
std::vector<Probe> probe(const Artifact&, Region, std::stop_token, const Limits&);
std::filesystem::path fetch(const Artifact&, Region, const std::filesystem::path&, std::stop_token, Progress,
                            const Limits&);
} // namespace nh::download_detail
