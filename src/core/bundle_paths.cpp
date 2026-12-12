#include "bundle_paths.h"
#include "filesystem_internal.h"
#include <cstdlib>
#include <sstream>
#include <stdexcept>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace nh {
namespace {
namespace fs = std::filesystem;
fs::path directory(const char* key, const fs::path& fallback) {
    const auto* value = std::getenv(key);
    auto result = value && *value ? fs::path(value) : fallback;
    if (!result.is_absolute() || result == result.root_path() || result.string().find('\0') != std::string::npos)
        throw std::runtime_error("Application directory unavailable");
    return result.lexically_normal();
}
fs::path ownExecutable() {
#ifdef __APPLE__
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string bytes(size, '\0');
    if (_NSGetExecutablePath(bytes.data(), &size) == 0) return fs::weakly_canonical(bytes.c_str());
#elif defined(__linux__)
    std::error_code error;
    const auto result = fs::read_symlink("/proc/self/exe", error);
    if (!error) return result;
#endif
    throw std::runtime_error("Application executable unavailable");
}
}
ApplicationPaths productionApplicationPaths(const fs::path& executable) {
    const auto home = directory("HOME", {});
    ApplicationPaths paths;
#ifdef __APPLE__
    paths.state = home / "Library/Application Support/NixHarbor/NixHarbor";
    paths.cache = home / "Library/Caches/NixHarbor/NixHarbor";
    paths.preferences = home / "Library/Preferences/NixHarbor/NixHarbor/preferences.ini";
#else
    paths.state = directory("XDG_DATA_HOME", home / ".local/share") / "NixHarbor/NixHarbor";
    paths.cache = directory("XDG_CACHE_HOME", home / ".cache") / "NixHarbor/NixHarbor";
    paths.preferences = directory("XDG_CONFIG_HOME", home / ".config") / "NixHarbor/NixHarbor/preferences.ini";
#endif
    const auto binary = executable.empty() ? ownExecutable() : fs::absolute(executable).lexically_normal();
    paths.catalog = (binary.parent_path() / "../share/nixharbor/catalog").lexically_normal();
    // An existing installed catalog, even an invalid one, always takes
    // precedence. The compiled source fallback is only for development builds.
    if (!fs::exists(paths.catalog / "sample-catalog.json")) {
#ifdef NH_CATALOG_DIR
        paths.catalog = NH_CATALOG_DIR;
#endif
    }
    return paths;
}
Region savedMirrorPreference(const fs::path& preferences) {
    try {
        const auto file = fs::canonical(preferences.parent_path()) / preferences.filename();
        std::istringstream input(file_detail::read(file, 64 * 1024));
        std::string line;
        bool general = true;
        Region result = Region::Auto;
        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.starts_with('[')) general = line == "[General]";
            if (!general) continue;
            if (line == "region=0") result = Region::Auto;
            if (line == "region=1") result = Region::China;
            if (line == "region=2") result = Region::Global;
        }
        return result;
    } catch (...) { return Region::Auto; }
}
} // namespace nh
