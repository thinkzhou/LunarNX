#pragma once

#include "../api/xbox_api_client.h"

#include <cstddef>
#include <limits>
#include <string>
#include <vector>

namespace lunar::ui {

enum class CloudLibraryFilter {
    All,
    Recent,
    New,
};

enum class CloudLibrarySort {
    Title,
    Publisher,
    RecentFirst,
};

// One page is exactly two rows on the 1280x720 handheld canvas.
constexpr size_t kCloudColumns = 6;
constexpr size_t kCloudPageSize = kCloudColumns * 2;

struct CloudLibraryPage {
    size_t index = 0;
    size_t count = 0;
    size_t begin = 0;
    size_t end = 0;

    bool hasPrevious() const { return index > 0; }
    bool hasNext() const { return index + 1 < count; }
    size_t focusSlot(size_t preferred) const;
};

CloudLibraryPage cloudPageFor(size_t total, size_t requested_index);
void applyCloudMetadata(api::CloudTitle& title, const api::CloudTitle& update);

struct CloudLibraryViewModel {
    std::vector<api::CloudTitle> items;
    size_t total_matches = 0;
};

// A rebuild can reorder every row. Keep only the selected game's IDs and
// its absolute position so the previous model can be released immediately.
struct CloudLibraryAnchor {
    std::string title_id;
    std::string product_id;
    size_t index = 0;
};

CloudLibraryAnchor cloudAnchorFor(const CloudLibraryViewModel& model,
                                  const CloudLibraryPage& page, size_t slot);
// Absolute index in the new model, or zero for an empty result.
size_t resolveCloudAnchor(const CloudLibraryViewModel& model, const CloudLibraryAnchor& anchor);

CloudLibraryViewModel buildCloudLibraryViewModel(
    const std::vector<api::CloudTitle>& library,
    const std::vector<api::CloudTitle>& recent,
    const std::vector<api::CloudTitle>& newly_added,
    const std::string& query,
    CloudLibraryFilter filter,
    CloudLibrarySort sort,
    size_t visible_limit = std::numeric_limits<size_t>::max());

const char* cloudLibraryFilterKey(CloudLibraryFilter filter);
const char* cloudLibrarySortKey(CloudLibrarySort sort);
CloudLibraryFilter nextCloudLibraryFilter(CloudLibraryFilter filter);
CloudLibrarySort nextCloudLibrarySort(CloudLibrarySort sort);

} // namespace lunar::ui
