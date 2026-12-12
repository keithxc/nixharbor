#pragma once
#include <filesystem>
#include <iosfwd>
#include <string>
#include <vector>

namespace nh::bundle_cli {
int run(const std::vector<std::string>& args, std::ostream& out, std::ostream& error,
        const std::filesystem::path& executable = {});
} // namespace nh::bundle_cli
