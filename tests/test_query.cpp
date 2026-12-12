#include "../src/core/catalog_internal.h"
#include "../src/core/catalog_query.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace {
using J = nlohmann::json;
int checks = 0;
void check(bool ok, const char* message) {
    ++checks;
    if (!ok)
        throw std::runtime_error(message);
}
void rejects(const std::function<void()>& action, const char* message) {
    bool rejected = false;
    try {
        action();
    } catch (const std::exception&) {
        rejected = true;
    }
    check(rejected, message);
}
nh::App app(std::string id, std::string category) {
    nh::App result;
    result.appId = std::move(id);
    result.category = std::move(category);
    return result;
}
std::vector<std::string> ids(const std::vector<const nh::App*>& apps) {
    std::vector<std::string> result;
    for (const auto* item : apps)
        result.push_back(item->appId);
    return result;
}
void unicodeSearch() {
    auto item = app("unicode", "custom");
    item.nameEn = "Straße Café";
    item.nameZh = "中文应用";
    item.publisher = "ÉDITEUR";
    item.aliases = {"Μάϊος", "ΟΣ", "WeIxIn", "😀工具"};
    item.summaryEn = "Résumé editing";
    item.summaryZh = "编辑照片";
    item.keywords = {"Ångström", "한국어", "ﬃ", "𐐀"};
    check(nh::matches(item, "STRASSE"), "full German sharp-s case folding");
    check(nh::matches(item, "STRAẞE"), "capital sharp-s case folding");
    check(nh::matches(item, "Cafe\xcc\x81"), "decomposed query matches composed name");
    item.nameEn = "Cafe\xcc\x81 Straße";
    check(nh::matches(item, "CAFÉ"), "composed query matches decomposed name");
    check(nh::matches(item, "éditeur"), "publisher remains searchable with Unicode folding");
    check(nh::matches(item, "中文"), "Chinese localized name substring");
    check(nh::matches(item, "照片"), "Chinese localized summary");
    check(nh::matches(item, "RÉSUMÉ"), "English localized summary");
    check(nh::matches(item, "ＡＮＧＳＴＲＯＭ") == false, "normalization does not remove accents");
    check(nh::matches(item, "A\xcc\x8angström"), "canonical normalization in keywords");
    check(nh::matches(item, "한국어"), "decomposed Hangul keyword normalization");
    check(nh::matches(item, "FFI"), "compatibility ligature folding");
    check(nh::matches(item, "𐐨"), "supplementary-plane case folding");
    check(nh::matches(item, "οσ"), "Greek ordinary sigma");
    check(nh::matches(item, "ος"), "Greek final sigma case folding");
    check(nh::matches(item, "\xe3\x80\x80ＷＥＩＸＩＮ\xc2\xa0"), "full-width alias and Unicode trim");
    check(nh::matches(item, "  WeIxIn\t\r\n"), "legacy alias and ASCII trim");
    check(nh::matches(item, "😀"), "supplementary-plane alias");
    check(nh::matches(item, "unicode"), "application ID");
    check(nh::matches(item, "CUSTOM"), "unknown category ID search");
    check(nh::matches(item, "\xe3\x80\x80\xc2\xa0\t\n"), "Unicode whitespace query accepts all");
    check(!nh::matches(item, "missing"), "ordinary search miss");
    check(!nh::matches(item, "\xff"), "invalid UTF-8 query rejected");
    check(!nh::matches(item, std::string("Cafe\0Straße", 12)), "embedded NUL is not truncated");
    check(!nh::matches(item, "Straße", "CUSTOM"), "category filters preserve exact ID matching");
    check(!nh::matches(item, "", "other"), "empty query still applies category filter");
    auto boundary = app("left", "unknown");
    boundary.nameEn = "right";
    boundary.aliases = {"one", "two"};
    check(!nh::matches(boundary, "left right"), "query cannot span metadata fields");
    check(!nh::matches(boundary, "one two"), "query cannot span aliases");
}
void catalogSearch() {
    auto z = app("z-app", "media");
    z.nameEn = "Shared name";
    auto a = app("a-app", "communication");
    a.nameEn = "Shared name";
    a.aliases = {"weixin"};
    auto b = app("b-app", "media");
    auto custom = app("new-app", "future-category");
    auto uncategorized = app("other-app", "");
    nh::Catalog catalog{1, {z, custom, b, uncategorized, a}};
    const auto original = catalog.apps;
    check(ids(nh::queryCatalog(catalog, "")) ==
              std::vector<std::string>{"a-app", "b-app", "new-app", "other-app", "z-app"},
          "empty query returns all apps sorted by ID");
    check(ids(nh::queryCatalog(catalog, "shared")) == std::vector<std::string>{"a-app", "z-app"},
          "query results sorted by ID rather than input order or display name");
    check(ids(nh::queryCatalog(catalog, "", "media")) == std::vector<std::string>{"b-app", "z-app"},
          "category-only selection sorted by ID");
    check(ids(nh::queryCatalog(catalog, "SHARED", "communication")) == std::vector<std::string>{"a-app"},
          "query and category filters intersect");
    check(nh::queryCatalog(catalog, "weixin", "media").empty(), "alias cannot bypass category filter");
    check(nh::queryCatalog(catalog, "", "absent").empty(), "unknown category does not select other IDs");
    check(nh::queryCatalog(catalog, "\xff").empty(), "invalid query returns no results");
    check(nh::queryCatalog(catalog, "a-app").front() == &catalog.apps.back(), "results borrow catalog apps");
    check(nh::catalogCategories(catalog) ==
              std::vector<std::string>{"communication", "future-category", "media"},
          "categories are unique nonempty IDs sorted by ID");
    check(nh::catalogCategories(nh::Catalog{}).empty(), "empty catalog has no category IDs");
    check(nh::queryCatalog(nh::Catalog{}, "").empty(), "empty catalog has no results");
    check(catalog.apps == original, "queries never reorder or mutate input storage");
    std::reverse(catalog.apps.begin(), catalog.apps.end());
    check(ids(nh::queryCatalog(catalog, "shared")) == std::vector<std::string>{"a-app", "z-app"},
          "results independent of catalog ordering");
    check(nh::categoryLabel("future-category", true) == "future-category" &&
              nh::categoryLabel("future-category", false) == "future-category",
          "unknown category label fallback preserves ID");
    check(nh::categoryLabel("", true).empty(), "empty category label");
    for (const auto& id :
         {"media", "communication", "graphics", "utilities", "internet", "office", "development"}) {
        const auto item = app("example", id);
        check(nh::categoryLabel(id, false) != id && !nh::categoryLabel(id, true).empty(),
              "known category labels");
        check(nh::matches(item, nh::categoryLabel(id, false)), "English category label is searchable");
        check(nh::matches(item, nh::categoryLabel(id, true)), "Chinese category label is searchable");
    }
    check(nh::matches(z, "媒体") && nh::matches(z, "影音"), "media label aliases");
    check(nh::matches(a, "社交") && nh::matches(a, "通讯"), "communication label aliases");
}
void summaries() {
    for (const auto& id : {"vlc", "wechat", "qq", "gimp", "inkscape", "alacritty", "firefox", "libreoffice",
                           "vscodium", "obs-studio", "audacity", "thunderbird"}) {
        auto item = app(id, "");
        check(!nh::appSummary(item, false).empty() && !nh::appSummary(item, true).empty(),
              "bundled fallback summaries");
        check(nh::matches(item, nh::appSummary(item, false)), "shared English fallback is searchable");
        check(nh::matches(item, nh::appSummary(item, true)), "shared Chinese fallback is searchable");
    }
    auto item = app("firefox", "internet");
    check(nh::matches(item, "browse the web") && nh::matches(item, "网页"), "useful sample summary search");
    item.summaryEn = "Special English summary";
    check(nh::appSummary(item, false) == item.summaryEn && nh::appSummary(item, true) == item.summaryEn,
          "single-language metadata reused before built-in fallback");
    check(!nh::matches(item, "browse the web"), "overridden fallback is no longer invisible searchable text");
    item.summary = "Generic summary";
    check(nh::appSummary(item, true) == item.summary, "generic summary before other-language metadata");
    item.summaryZh = "专用中文摘要";
    check(nh::appSummary(item, true) == item.summaryZh && nh::appSummary(item, false) == item.summaryEn,
          "localized summary takes precedence");
    check(nh::matches(item, "GENERIC SUMMARY"), "generic summary metadata search");
    auto unknown = app("unknown", "new");
    unknown.nameEn = "English name";
    unknown.nameZh = "中文名称";
    check(nh::appSummary(unknown, false) == unknown.nameEn && nh::appSummary(unknown, true) == unknown.nameZh,
          "unrecognized apps use display names");
    unknown.nameEn.clear();
    unknown.nameZh.clear();
    check(nh::appSummary(unknown, true) == "unknown", "ID is final summary fallback");
}
void metadata(const std::filesystem::path& source) {
    std::ifstream input(source / "sample-catalog.json", std::ios::binary);
    if (!input)
        throw std::runtime_error("cannot read sample catalog");
    const std::string bytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    const auto sample = J::parse(bytes);
    const auto issue = sample.at("issuedAt").get<std::string>();
    using namespace std::chrono;
    const auto now = sys_days{year{std::stoi(issue.substr(0, 4))} /
                              month{static_cast<unsigned>(std::stoi(issue.substr(5, 2)))} /
                              day{static_cast<unsigned>(std::stoi(issue.substr(8, 2)))}} +
                     hours{std::stoi(issue.substr(11, 2))} + minutes{std::stoi(issue.substr(14, 2))} +
                     seconds{std::stoi(issue.substr(17, 2))};
    const auto original = nh::catalog_detail::validateBytes(bytes, now);
    check(!original.apps.empty(), "original signed sample structure still validates");
    for (const auto& item : original.apps)
        check(item.summary.empty() && item.summaryEn.empty() && item.summaryZh.empty() &&
                  item.keywords.empty(),
              "absent optional metadata remains empty");
    auto candidate = sample;
    auto& first = candidate["apps"][0];
    first["summary"] = "Portable playback";
    first["summaryEn"] = "Straße media";
    first["summaryZh"] = "视频播放器";
    first["keywords"] = {"Café", "影视", "𐐀"};
    const auto enriched = nh::catalog_detail::validateBytes(candidate.dump(), now);
    const auto& item = enriched.apps.front();
    check(item.summary == "Portable playback" && item.summaryEn == "Straße media" &&
              item.summaryZh == "视频播放器" && item.keywords.size() == 3,
          "optional metadata round-trips through strict shared validator");
    check(nh::matches(item, "STRASSE") && nh::matches(item, "Cafe\xcc\x81") && nh::matches(item, "影视"),
          "validated metadata participates in normalized search");
    check(item != original.apps.front(), "optional metadata participates in catalog receipt equality");
    check(!nh::catalog_detail::verifiedIdentity(enriched),
          "unsigned metadata validation grants no verification receipt");
    auto invalid = [&](const char* field, const J& value, const char* reason) {
        auto bad = candidate;
        bad["apps"][0][field] = value;
        rejects([&] { nh::catalog_detail::validateBytes(bad.dump(), now); }, reason);
    };
    for (const auto* field : {"summary", "summaryEn", "summaryZh"}) {
        invalid(field, "", "empty summary rejected");
        invalid(field, nullptr, "null summary rejected");
        invalid(field, J::array(), "non-string summary rejected");
        invalid(field, std::string(1025, 'a'), "oversized summary rejected");
        invalid(field, "line\nbreak", "summary controls rejected");
        // Runtime bounds are bytes, so this is 1026 bytes despite only 342 characters.
        std::string longChinese;
        for (int i = 0; i < 342; ++i)
            longChinese += "中";
        invalid(field, longChinese, "UTF-8 summary byte limit enforced");
    }
    invalid("keywords", "word", "non-array keywords rejected");
    invalid("keywords", nullptr, "null keywords rejected");
    invalid("keywords", J::array({1}), "non-string keyword rejected");
    invalid("keywords", J::array({""}), "empty keyword rejected");
    invalid("keywords", J::array({"repeat", "repeat"}), "duplicate keyword rejected");
    invalid("keywords", J::array({std::string(129, 'x')}), "oversized keyword rejected");
    invalid("keywords", J::array({"control\tcharacter"}), "keyword controls rejected");
    auto many = J::array();
    for (int i = 0; i < 33; ++i)
        many.push_back("keyword-" + std::to_string(i));
    invalid("keywords", many, "keyword count bounded");
    candidate["apps"][0]["keywords"] = J::array();
    check(nh::catalog_detail::validateBytes(candidate.dump(), now).apps.front().keywords.empty(),
          "empty keyword list allowed");
    auto boundary = candidate;
    boundary["apps"][0]["summaryEn"] = std::string(1024, 's');
    for (int i = 0; i < 32; ++i)
        boundary["apps"][0]["keywords"].push_back(std::string(126, 'k') + (i < 10 ? "0" : "") +
                                                  std::to_string(i));
    check(nh::catalog_detail::validateBytes(boundary.dump(), now).apps.front().keywords.size() == 32,
          "maximum valid summary length and keyword lengths/count accepted");
    invalid("unexpected", "field", "unknown app metadata still rejected");
    invalid("category", "future-category", "search extensibility does not relax signed category allowlist");
    invalid("appId", "unreviewed", "search extensibility does not relax app allowlist");
    auto missing = candidate;
    missing["apps"][0].erase("aliases");
    rejects([&] { nh::catalog_detail::validateBytes(missing.dump(), now); },
            "existing required fields stay required");
    auto rootField = candidate;
    rootField["summary"] = "app-only metadata";
    rejects([&] { nh::catalog_detail::validateBytes(rootField.dump(), now); },
            "optional metadata is not allowed at the root");
    auto artifactField = candidate;
    artifactField["apps"][0]["artifacts"][0]["keywords"] = J::array();
    rejects([&] { nh::catalog_detail::validateBytes(artifactField.dump(), now); },
            "artifact field validation remains strict");
    auto unreviewed = candidate;
    unreviewed["apps"][0]["artifacts"][0]["global"] = {"https://unreviewed.invalid/source"};
    rejects([&] { nh::catalog_detail::validateBytes(unreviewed.dump(), now); },
            "optional metadata cannot relax reviewed source allowlists");
}
} // namespace

int main(int argc, char** argv) {
    try {
        unicodeSearch();
        catalogSearch();
        summaries();
        metadata(argc > 1 ? std::filesystem::path(argv[1])
                          : std::filesystem::path(__FILE__).parent_path().parent_path() / "catalog");
        std::cout << "query: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "query test failed: " << error.what() << '\n';
        return 1;
    }
}
