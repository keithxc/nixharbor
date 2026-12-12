#pragma once
#include <filesystem>
#include <string>
#include <cstddef>
#include <cstdint>

namespace nh::file_detail {
// Managed children must be plain single-link files; configured boundaries may
// be canonicalized by their caller before entering this strict layer.
void plainFile(const std::filesystem::path&);
void ownedDirectory(const std::filesystem::path&);
void directories(const std::filesystem::path&);
std::string read(const std::filesystem::path&, std::size_t limit);
void validateFd(int);
int openDirectory(const std::filesystem::path&);
int openFile(const std::filesystem::path&, int flags, unsigned mode = 0600);
} // namespace nh::file_detail
