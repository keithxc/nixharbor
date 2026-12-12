#include "catalog_query.h"

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <unicode/uchar.h>
#include <unicode/unorm2.h>
#include <unicode/ustring.h>

namespace nh {
namespace {
struct Category {
    std::string_view id, en, zh, aliases;
};
constexpr std::array categories{
    Category{"communication", "Communication", "通讯", "社交 沟通 聊天 通信"},
    Category{"development", "Development", "开发", "开发工具 编程"},
    Category{"graphics", "Graphics", "图形", "图像 图像设计"},
    Category{"internet", "Internet", "网络", "互联网 上网"},
    Category{"media", "Multimedia", "多媒体", "影音 媒体 音视频"},
    Category{"office", "Productivity", "生产力", "办公"},
    Category{"utilities", "Utilities", "工具", "实用工具"},
};
struct Description {
    std::string_view id, en, zh;
};
constexpr std::array descriptions{
    Description{"vlc", "Play videos, music and media streams.", "播放视频、音乐和媒体流。"},
    Description{"wechat", "Chat, make calls and share files with WeChat.", "使用微信聊天、通话和分享文件。"},
    Description{"qq", "Chat, make calls and share files with QQ.", "使用 QQ 聊天、通话和分享文件。"},
    Description{"gimp", "Edit photos and create images.", "编辑照片和创作图像。"},
    Description{"inkscape", "Create and edit vector graphics.", "创作和编辑矢量图形。"},
    Description{"alacritty", "A fast terminal emulator.", "快速的终端模拟器。"},
    Description{"firefox", "Browse the web with Firefox.", "使用 Firefox 浏览网页。"},
    Description{"libreoffice", "Create documents, spreadsheets and presentations.",
                "制作文档、电子表格和演示文稿。"},
    Description{"vscodium", "Write and edit code.", "编写和编辑代码。"},
    Description{"obs-studio", "Record your screen and stream live video.", "录制屏幕和直播视频。"},
    Description{"audacity", "Record and edit audio.", "录制和编辑音频。"},
    Description{"thunderbird", "Read and manage email.", "阅读和管理电子邮件。"},
};
using Folded = std::basic_string<UChar>;
std::optional<Folded> fold(const std::string& text) {
    if (text.size() > static_cast<std::size_t>(std::numeric_limits<int32_t>::max()))
        return std::nullopt;
    UErrorCode status = U_ZERO_ERROR;
    int32_t size = 0;
    u_strFromUTF8(nullptr, 0, &size, text.data(), static_cast<int32_t>(text.size()), &status);
    if (status != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(status))
        return std::nullopt; // Invalid UTF-8 never becomes a replacement-character match.
    Folded utf16(static_cast<std::size_t>(size), 0);
    status = U_ZERO_ERROR;
    u_strFromUTF8(utf16.data(), size, nullptr, text.data(), static_cast<int32_t>(text.size()), &status);
    if (U_FAILURE(status))
        return std::nullopt;
    status = U_ZERO_ERROR;
    const auto* normalizer = unorm2_getNFKCCasefoldInstance(&status);
    if (U_FAILURE(status))
        throw std::runtime_error("Catalog search: ICU normalization unavailable");
    size =
        unorm2_normalize(normalizer, utf16.data(), static_cast<int32_t>(utf16.size()), nullptr, 0, &status);
    if (status != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(status))
        throw std::runtime_error("Catalog search: ICU normalization failed");
    Folded result(static_cast<std::size_t>(size), 0);
    status = U_ZERO_ERROR;
    unorm2_normalize(normalizer, utf16.data(), static_cast<int32_t>(utf16.size()), result.data(), size,
                     &status);
    if (U_FAILURE(status))
        throw std::runtime_error("Catalog search: ICU normalization failed");
    return result;
}
std::optional<Folded> queryText(const std::string& query) {
    auto result = fold(query);
    if (result) {
        // Unicode White_Space code points are all in the BMP.
        const auto space = [](UChar c) { return u_isUWhiteSpace(c); };
        const auto first = std::find_if_not(result->begin(), result->end(), space);
        const auto last = std::find_if_not(result->rbegin(), result->rend(), space).base();
        *result = first < last ? Folded(first, last) : Folded{};
    }
    return result;
}
bool matchesQuery(const App& app, const Folded& query, const std::string& category) {
    if (!category.empty() && category != app.category)
        return false;
    if (query.empty())
        return true;
    const auto contains = [&](const std::string& value) {
        const auto normalized = fold(value);
        return normalized && normalized->find(query) != Folded::npos;
    };
    for (const auto* value : {&app.appId, &app.nameEn, &app.nameZh, &app.publisher, &app.category,
                              &app.summary, &app.summaryEn, &app.summaryZh})
        if (contains(*value))
            return true;
    if (contains(categoryLabel(app.category, false)) || contains(categoryLabel(app.category, true)) ||
        contains(appSummary(app, false)) || contains(appSummary(app, true)))
        return true;
    for (const auto& item : categories)
        if (item.id == app.category && contains(std::string(item.aliases)))
            return true;
    for (const auto* values : {&app.aliases, &app.keywords})
        if (std::any_of(values->begin(), values->end(), contains))
            return true;
    return false;
}
} // namespace

bool matches(const App& app, const std::string& query, const std::string& category) {
    const auto normalized = queryText(query);
    return normalized && matchesQuery(app, *normalized, category);
}
std::vector<const App*> queryCatalog(const Catalog& catalog, const std::string& query,
                                     const std::string& category) {
    std::vector<const App*> result;
    const auto normalized = queryText(query);
    if (!normalized)
        return result;
    for (const auto& app : catalog.apps)
        if (matchesQuery(app, *normalized, category))
            result.push_back(&app);
    std::stable_sort(result.begin(), result.end(),
                     [](const App* a, const App* b) { return a->appId < b->appId; });
    return result;
}
std::vector<std::string> catalogCategories(const Catalog& catalog) {
    std::set<std::string> ids;
    for (const auto& app : catalog.apps)
        if (!app.category.empty())
            ids.insert(app.category);
    return {ids.begin(), ids.end()};
}
std::string categoryLabel(const std::string& id, bool chinese) {
    for (const auto& item : categories)
        if (item.id == id)
            return std::string(chinese ? item.zh : item.en);
    return id;
}
std::string appSummary(const App& app, bool chinese) {
    const auto& preferred = chinese ? app.summaryZh : app.summaryEn;
    if (!preferred.empty())
        return preferred;
    if (!app.summary.empty())
        return app.summary;
    const auto& other = chinese ? app.summaryEn : app.summaryZh;
    if (!other.empty())
        return other;
    for (const auto& item : descriptions)
        if (item.id == app.appId)
            return std::string(chinese ? item.zh : item.en);
    const auto& name = chinese && !app.nameZh.empty() ? app.nameZh : app.nameEn;
    return name.empty() ? app.appId : name;
}
} // namespace nh
