#pragma once

#include "download.h"
#include <memory>

namespace nh {
enum class TaskState { Running, Installed, Paused, Cancelled };
struct Task {
    TaskState state{};
    std::uint64_t done{}, total{};
    std::string error;
};
class Store {
  public:
    Store(std::filesystem::path stateDir, std::filesystem::path cacheDir);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    // appId -> installed version, including apps removed from the latest catalog.
    std::map<std::string, std::string> installed() const;
    void install(const App&, Region);
    void cancel(const std::string&);
    std::map<std::string, Task> tasks() const;
    void open(const std::string&);
    void uninstall(const std::string&, bool cleanPersonalData = false);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace nh
