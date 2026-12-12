#include "download_internal.h"
#include "filesystem_internal.h"
#include <sys/stat.h>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <sys/file.h>
#include <thread>
#include <unistd.h>

namespace nh::download_detail {
namespace fs = std::filesystem;
namespace {
void cancelled(std::stop_token stop) {
    if (stop.stop_requested())
        throw std::runtime_error("Download cancelled");
}
void retryBackoff(unsigned attempt, std::stop_token stop) {
    // 100, 200, 400, 800, then 1000 ms. Never sleep after the last attempt;
    // polling keeps cancellation responsive during a retry wait.
    const auto delay = std::chrono::milliseconds(attempt >= 5 ? 1000 : 100u << (attempt - 1));
    const auto end = std::chrono::steady_clock::now() + delay;
    while (std::chrono::steady_clock::now() < end) {
        cancelled(stop);
        std::this_thread::sleep_until(std::min(end, std::chrono::steady_clock::now() +
                                                      std::chrono::milliseconds(10)));
    }
    cancelled(stop);
}
using file_detail::plainFile;
class Lock {
    int fd{-1};

  public:
    Lock(const fs::path& path, std::stop_token stop) {
        fd = file_detail::openFile(path, O_CREAT | O_RDWR);
        if (fd < 0)
            throw std::runtime_error("Cannot lock download cache");
        try {
            file_detail::validateFd(fd);
            struct stat st{};
            if (fstat(fd, &st) || st.st_uid != geteuid() || (st.st_mode & 0022))
                throw std::runtime_error("Unsafe download lock ownership or permissions");
        } catch (...) {
            ::close(fd);
            fd = -1;
            throw;
        }
        while (::flock(fd, LOCK_EX | LOCK_NB)) {
            if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) {
                ::close(fd);
                fd = -1;
                throw std::runtime_error("Cannot lock download cache");
            }
            if (stop.stop_requested()) {
                ::close(fd);
                fd = -1;
                cancelled(stop);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    ~Lock() {
        if (fd >= 0) {
            ::flock(fd, LOCK_UN);
            ::close(fd);
        }
    }
};
std::set<std::string> readBans(const fs::path& path) {
    plainFile(path);
    if (!fs::exists(path))
        return {};
    try {
        auto j = nlohmann::json::parse(file_detail::read(path, 65536));
        if (!j.is_object() || j.size() != 1 || !j.at("urls").is_array() || j.at("urls").size() > 16)
            throw std::runtime_error("Invalid mirror ban state");
        auto result = j.at("urls").get<std::set<std::string>>();
        for (const auto& url : result)
            if (url.size() > 2048 || !safeUrl(url))
                throw std::runtime_error("Invalid banned URL");
        return result;
    } catch (const std::exception&) {
        throw std::runtime_error("Cannot read mirror ban state: " + path.string());
    }
}
void saveBans(const fs::path& path, const std::set<std::string>& bans) {
    auto tmp = path;
    tmp += ".tmp";
    plainFile(tmp);
    struct Directory {
        int fd;
        ~Directory() { ::close(fd); }
    } parent{file_detail::openDirectory(path.parent_path())};
    const int fd = ::openat(parent.fd, tmp.filename().c_str(),
                            O_WRONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (fd < 0)
        throw std::runtime_error("Cannot persist mirror ban state");
    try {
        file_detail::validateFd(fd);
        if (::ftruncate(fd, 0))
            throw std::runtime_error("Cannot reset mirror ban state");
        const auto bytes = nlohmann::json{{"urls", bans}}.dump(2) + "\n";
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto count = ::write(fd, bytes.data() + offset, bytes.size() - offset);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                throw std::runtime_error("Cannot persist mirror ban state");
            offset += static_cast<std::size_t>(count);
        }
        if (::fsync(fd) || ::renameat(parent.fd, tmp.filename().c_str(), parent.fd, path.filename().c_str()) ||
            ::fsync(parent.fd))
            throw std::runtime_error("Cannot commit mirror ban state");
        ::close(fd);
    } catch (...) {
        ::close(fd);
        throw;
    }
}
void checkSpace(const fs::path& cache, std::uint64_t size, std::uint64_t partial) {
    auto budget = diskBudget(size, partial, fs::space(cache).available);
    if (budget.deficit)
        throw std::runtime_error(diskDeficitMessage(budget.deficit));
}
bool verified(const fs::path& path, const Artifact& a, std::stop_token stop) {
    return fs::exists(path) && fs::file_size(path) == a.size && digestFile(path, stop) == a.sha256;
}
} // namespace
DiskBudget diskBudget(std::uint64_t size, std::uint64_t partial, std::uint64_t available) {
    const auto remaining = size - std::min(size, partial);
    return {remaining, remaining > available ? remaining - available : 0};
}
std::string diskDeficitMessage(std::uint64_t bytes) {
    static constexpr std::array<const char*, 7> units{"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    long double value = bytes;
    std::size_t unit = 0;
    while (value >= 1024 && unit + 1 < units.size()) {
        value /= 1024;
        ++unit;
    }
    std::ostringstream message;
    message << "Insufficient disk space: need " << bytes << " more bytes (" << std::fixed
            << std::setprecision(2) << value << ' ' << units[unit] << ")";
    return message.str();
}
std::string digestFile(const fs::path& path, std::stop_token stop) {
    cancelled(stop);
    file_detail::plainFile(path);
    const int raw = file_detail::openFile(path, O_RDONLY);
    if (raw < 0)
        throw std::runtime_error("Cannot read cached download");
    struct Reader {
        int fd;
        ~Reader() { ::close(fd); }
    } in{raw};
    file_detail::validateFd(in.fd);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("SHA-256 initialization failed");
    std::array<char, 65536> buffer{};
    for (;;) {
        cancelled(stop);
        auto count = ::read(in.fd, buffer.data(), buffer.size());
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            throw std::runtime_error("Cannot read cached download");
        if (!count)
            break;
        if (EVP_DigestUpdate(ctx.get(), buffer.data(), static_cast<std::size_t>(count)) != 1)
            throw std::runtime_error("SHA-256 update failed");
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned length = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest.data(), &length) != 1)
        throw std::runtime_error("SHA-256 finalization failed");
    std::ostringstream hex;
    for (unsigned i = 0; i < length; ++i)
        hex << std::hex << std::setw(2) << std::setfill('0') << unsigned(digest[i]);
    return hex.str();
}
fs::path fetch(const Artifact& a, Region region, const fs::path& cache, std::stop_token stop,
               Progress progress, const Limits& limits) {
    cancelled(stop);
    if (a.sha256.size() != 64 || a.sha256.find_first_not_of("0123456789abcdef") != std::string::npos ||
        !a.size || a.sha256 == std::string(64, '0') ||
        a.size > static_cast<std::uint64_t>(std::numeric_limits<curl_off_t>::max()))
        throw std::runtime_error("Invalid signed download size or SHA-256");
    if (limits.attempts == 0 || limits.connectMs <= 0 || limits.transferMs <= 0 || limits.probeMs <= 0)
        throw std::runtime_error("Invalid download limits");
    file_detail::directories(cache);
    Lock lock(cache / (a.sha256 + ".lock"), stop);
    auto final = cache / (a.sha256 + ".blob");
    auto partial = cache / (a.sha256 + ".part");
    auto banPath = cache / (a.sha256 + ".banned.json");
    plainFile(final);
    plainFile(partial);
    auto bans = readBans(banPath);
    if (verified(final, a, stop)) {
        if (progress)
            progress(a.size, a.size);
        return final;
    }
    if (fs::exists(final))
        fs::remove(final);
    if (verified(partial, a, stop)) {
        fs::rename(partial, final);
        return final;
    }
    if (fs::exists(partial) && fs::file_size(partial) >= a.size)
        fs::remove(partial);
    auto urls = mirrors(a, region);
    std::erase_if(urls, [&](const auto& u) { return bans.contains(u); });
    checkSpace(cache, a.size, fs::exists(partial) ? fs::file_size(partial) : 0);
    if (region == Region::Auto) {
        Artifact allowed = a;
        allowed.cn.clear();
        allowed.global = urls;
        urls.clear();
        for (const auto& p : probe(allowed, region, stop, limits))
            urls.push_back(p.url);
    }
    std::string last = "No eligible mirrors";
    for (const auto& url : urls) {
        bool completeRetryPending = false;
        bool completeRetryUsed = false;
        auto retryCompleteCopy = [&] {
            fs::remove(partial);
            last = "Resumed content SHA-256 mismatch";
            // The prefix may belong to another mirror. Give this URL one independent
            // full-copy attempt, including after the final normal retry, never a loop.
            if (!completeRetryUsed) {
                completeRetryUsed = true;
                completeRetryPending = true;
                last += "; retrying a complete copy";
            }
        };
        for (unsigned attempt = 0; attempt < limits.attempts || completeRetryPending;) {
            if (completeRetryPending)
                completeRetryPending = false;
            else
                ++attempt;
            cancelled(stop);
            const auto offset = fs::exists(partial) ? fs::file_size(partial) : 0;
            checkSpace(cache, a.size, offset);
            Response r;
            try {
                r = transfer(url, partial, offset, a.size, stop, progress, limits);
            } catch (const std::runtime_error& e) {
                cancelled(stop);
                last = e.what();
                break;
            }
            cancelled(stop);
            last = "HTTP " + std::to_string(r.status) + ": " + r.error;
            if (r.invalidRange) {
                // No unvalidated range data was appended. Retry this mirror from byte zero.
                fs::remove(partial);
                last = "Invalid or unsupported Range response";
                continue;
            }
            if (r.oversized) {
                bans.insert(url);
                saveBans(banPath, bans);
                fs::remove(partial);
                last = "Download exceeds signed exact size";
                break;
            }
            if (r.code == CURLE_OK && (r.status == 200 || r.status == 206)) {
                if (fs::file_size(partial) != a.size) {
                    bans.insert(url);
                    saveBans(banPath, bans);
                    fs::remove(partial);
                    last = "Download length differs from signed exact size";
                    break;
                }
                if (!verified(partial, a, stop)) {
                    if (offset) {
                        retryCompleteCopy();
                        continue;
                    }
                    bans.insert(url);
                    saveBans(banPath, bans);
                    fs::remove(partial);
                    last = "Download SHA-256 mismatch; mirror banned for this digest";
                    break;
                }
                fs::rename(partial, final);
                return final;
            }
            // Even when framing fails after all bytes arrived, validate the entire object.
            if (fs::exists(partial) && fs::file_size(partial) == a.size) {
                if (verified(partial, a, stop)) {
                    fs::rename(partial, final);
                    return final;
                }
                if (offset)
                    retryCompleteCopy();
                else {
                    fs::remove(partial);
                    bans.insert(url);
                    saveBans(banPath, bans);
                    last = "Download SHA-256 mismatch; mirror banned for this digest";
                    break;
                }
            }
            if (attempt < limits.attempts && !completeRetryPending &&
                (r.code != CURLE_OK || r.status == 429 || r.status >= 500))
                retryBackoff(attempt, stop);
        }
    }
    throw std::runtime_error("All download mirrors failed: " + last);
}
} // namespace nh::download_detail
namespace nh {
std::filesystem::path download(const Artifact& a, Region r, const std::filesystem::path& cache,
                               std::stop_token stop, Progress progress) {
    return download_detail::fetch(a, r, cache, stop, std::move(progress), {});
}
} // namespace nh
