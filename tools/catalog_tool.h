#pragma once

#include <filesystem>
#include <iosfwd>
#include <string>
#include <vector>

namespace nh::catalog_tool {
int run(const std::vector<std::string>& args, std::ostream& out, std::ostream& error);
namespace io {
std::string read(const std::filesystem::path&, std::size_t limit, bool secret = false);
void checkOutput(const std::filesystem::path&, bool secret = false);
void writeNew(const std::filesystem::path&, const std::string&, bool secret = false);
} // namespace io
} // namespace nh::catalog_tool
