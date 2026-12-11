#include "cloud_library_model.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace lunar::ui {
namespace {

// Preserve the existing byte-wise, locale-dependent folding for a whole
// rebuild without calling tolower on each byte of every title and ID.
struct FoldedKeys {
    std::array<char, 256> bytes;

    FoldedKeys() {
        for (size_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(i)));
        }
    }

    void lowerInPlace(std::string& value) const {
        for (char& c : value) c = bytes[static_cast<unsigned char>(c)];
    }

    std::string lower(std::string value) const {
        lowerInPlace(value);
        return value;
    }

    std::string identity(const api::CloudTitle& title) const {
        if (!title.title_id.empty()) return lower("t:" + title.title_id);
        if (!title.product_id.empty()) return lower("p:" + title.product_id);
        return lower("n:" + title.name);
    }
};

// Keep sort keys out of the comparator. The full display item (including its
// image URL) only needs to be copied after the visible limit is applied.
struct Match {
    const api::CloudTitle* title;
    bool recent;
    size_t rank;
    std::string name;
    std::string publisher;
};

} // namespace

CloudLibraryPage cloudPageFor(size_t total, size_t requested_index) {
    if (!total) return {};
    const size_t count = 1 + (total - 1) / kCloudPageSize;
    const size_t index = std::min(requested_index, count - 1);
    const size_t begin = index * kCloudPageSize;
    return {index, count, begin, begin + std::min(kCloudPageSize, total - begin)};
}

size_t CloudLibraryPage::focusSlot(size_t preferred) const {
    return end > begin ? std::min(preferred, end - begin - 1) : 0;
}

void applyCloudMetadata(api::CloudTitle& title, const api::CloudTitle& update) {
    if (title.product_id.empty() || title.product_id != update.product_id) return;
    if (!update.name.empty()) title.name = update.name;
    if (!update.publisher.empty()) title.publisher = update.publisher;
    if (!update.image_url.empty()) title.image_url = update.image_url;
    if (title.title_id.empty()) title.title_id = update.title_id;
}

CloudLibraryViewModel buildCloudLibraryViewModel(
    const std::vector<api::CloudTitle>& library,
    const std::vector<api::CloudTitle>& recent,
    const std::vector<api::CloudTitle>& newly_added,
    const std::string& query,
    CloudLibraryFilter filter,
    CloudLibrarySort sort,
    size_t visible_limit) {
    const FoldedKeys keys;
    std::unordered_map<std::string, size_t> recent_rank;
    recent_rank.reserve(recent.size());
    for (size_t index = 0; index < recent.size(); ++index) {
        recent_rank.emplace(keys.identity(recent[index]), index);
    }
    const auto normalized_query = keys.lower(query);
    const bool recent_only = normalized_query.empty() && filter == CloudLibraryFilter::Recent;
    const bool new_only = normalized_query.empty() && filter == CloudLibraryFilter::New;
    std::unordered_set<std::string> new_ids;
    if (new_only) {
        new_ids.reserve(newly_added.size());
        for (const auto& title : newly_added) new_ids.insert(keys.identity(title));
    }

    std::vector<Match> matches;
    const size_t estimate = new_only ? new_ids.size() :
        (recent_only ? recent.size() : library.size());
    matches.reserve(estimate);
    std::unordered_set<std::string> seen;
    seen.reserve(estimate);
    std::string searchable;
    for (const auto& title : library) {
        if (title.title_id.empty() && title.product_id.empty()) continue;
        if (!normalized_query.empty()) {
            // Reuse capacity and preserve queries that span field boundaries.
            searchable.assign(title.name).append(" ").append(title.publisher)
                .append(" ").append(title.title_id).append(" ").append(title.product_id);
            keys.lowerInPlace(searchable);
            if (searchable.find(normalized_query) == std::string::npos) continue;
        }
        auto id = keys.identity(title);
        if (new_only && !new_ids.count(id)) continue;
        const auto rank = recent_rank.find(id);
        const bool is_recent = title.is_recent || rank != recent_rank.end();
        if (recent_only && !is_recent) continue;
        if (!seen.insert(std::move(id)).second) continue;
        matches.push_back({&title, is_recent,
            rank == recent_rank.end() ? recent_rank.size() : rank->second,
            keys.lower(title.name), sort == CloudLibrarySort::Publisher
                ? keys.lower(title.publisher) : std::string{}});
    }

    // Sort pointers after growing matches, so even duplicate keys retain their
    // original order without moving or re-normalizing strings during the sort.
    std::vector<const Match*> order;
    order.reserve(matches.size());
    for (const auto& match : matches) order.push_back(&match);
    std::stable_sort(order.begin(), order.end(), [sort](const Match* left, const Match* right) {
        if (sort == CloudLibrarySort::RecentFirst) {
            if (left->recent != right->recent) return left->recent;
            if (left->recent && left->rank != right->rank) return left->rank < right->rank;
        } else if (sort == CloudLibrarySort::Publisher && left->publisher != right->publisher) {
            return left->publisher < right->publisher;
        }
        return left->name < right->name;
    });

    CloudLibraryViewModel result;
    result.total_matches = order.size();
    const size_t count = std::min(visible_limit, order.size());
    result.items.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        result.items.push_back(*order[i]->title);
        result.items.back().is_recent = order[i]->recent;
    }
    return result;
}

const char* cloudLibraryFilterKey(CloudLibraryFilter filter) {
    switch (filter) {
        case CloudLibraryFilter::Recent: return "lunarnx/main/filter_recent";
        case CloudLibraryFilter::New: return "lunarnx/main/filter_new";
        case CloudLibraryFilter::All:
        default: return "lunarnx/main/filter_all";
    }
}

const char* cloudLibrarySortKey(CloudLibrarySort sort) {
    switch (sort) {
        case CloudLibrarySort::Publisher: return "lunarnx/main/sort_publisher";
        case CloudLibrarySort::RecentFirst: return "lunarnx/main/sort_recent";
        case CloudLibrarySort::Title:
        default: return "lunarnx/main/sort_title";
    }
}

CloudLibraryFilter nextCloudLibraryFilter(CloudLibraryFilter filter) {
    switch (filter) {
        case CloudLibraryFilter::All: return CloudLibraryFilter::Recent;
        case CloudLibraryFilter::Recent: return CloudLibraryFilter::New;
        case CloudLibraryFilter::New:
        default: return CloudLibraryFilter::All;
    }
}

CloudLibrarySort nextCloudLibrarySort(CloudLibrarySort sort) {
    switch (sort) {
        case CloudLibrarySort::Title: return CloudLibrarySort::RecentFirst;
        case CloudLibrarySort::RecentFirst: return CloudLibrarySort::Publisher;
        case CloudLibrarySort::Publisher:
        default: return CloudLibrarySort::Title;
    }
}

} // namespace lunar::ui
