#pragma once
#include "store_internal.h"
#include <sys/stat.h>

namespace nh::storage_detail {
namespace fs = std::filesystem;
struct Directory {
    int fd;
    explicit Directory(const fs::path&);
    ~Directory();
    Directory(const Directory&) = delete;
};
struct Entry {
    std::string name;
    struct stat stat{};
};
std::vector<Entry> cacheEntries(const Directory&);
std::uint64_t rootBytes(const Directory&, const fs::path&);
bool unlinkEntry(const Directory&, const Entry&);
void add(std::uint64_t&, std::uint64_t);
std::pair<std::optional<std::uint64_t>, std::optional<std::uint64_t>>
closureUsage(const store_detail::Json&, const store_detail::Hooks&);
} // namespace nh::storage_detail
