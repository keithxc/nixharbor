#pragma once

#include "catalog.h"

namespace nh {
// UTF-8 substring search with ICU NFKC case folding and Unicode edge whitespace
// trimming. Category filters use exact IDs; an empty filter accepts all IDs.
// Results borrow Catalog::apps and are valid only while that storage is unchanged.
std::vector<const App*> queryCatalog(const Catalog&, const std::string& query,
                                     const std::string& category = {});
// Unique, nonempty category IDs, sorted bytewise by ID (independent of locale).
std::vector<std::string> catalogCategories(const Catalog&);
// Unknown category IDs are displayed verbatim in either language.
std::string categoryLabel(const std::string& id, bool chinese);
// Prefer localized catalog metadata, then generic summary, then the shared
// built-in description. UI consumers should use this same getter as search.
std::string appSummary(const App&, bool chinese);
} // namespace nh
