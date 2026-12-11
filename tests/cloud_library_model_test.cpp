#include "../src/ui/cloud_library_model.h"

#include <cassert>
#include <iostream>

using lunar::api::CloudTitle;
using lunar::ui::CloudLibraryFilter;
using lunar::ui::CloudLibrarySort;
using lunar::ui::buildCloudLibraryViewModel;

namespace {

CloudTitle title(const char* id, const char* name, const char* publisher) {
    CloudTitle value;
    value.title_id = id;
    value.product_id = id;
    value.name = name;
    value.publisher = publisher;
    return value;
}

} // namespace

int main() {
    const std::vector<CloudTitle> library {
        title("3", "Halo Infinite", "Xbox Game Studios"),
        title("1", "Forza Horizon 5", "Xbox Game Studios"),
        title("2", "Minecraft Dungeons", "Mojang"),
    };
    std::vector<CloudTitle> recent {library[1]};
    std::vector<CloudTitle> newly_added {library[2]};

    auto all = buildCloudLibraryViewModel(
        library, recent, newly_added, "", CloudLibraryFilter::All,
        CloudLibrarySort::Title, 2);
    assert(all.total_matches == 3);
    assert(all.items.size() == 2);
    assert(all.items[0].name == "Forza Horizon 5");
    assert(all.items[0].is_recent);

    auto search = buildCloudLibraryViewModel(
        library, recent, newly_added, "xbox", CloudLibraryFilter::All,
        CloudLibrarySort::Title, 20);
    assert(search.total_matches == 2);

    auto recent_only = buildCloudLibraryViewModel(
        library, recent, newly_added, "", CloudLibraryFilter::Recent,
        CloudLibrarySort::RecentFirst, 20);
    assert(recent_only.items.size() == 1);
    assert(recent_only.items[0].title_id == "1");

    auto new_only = buildCloudLibraryViewModel(
        library, recent, newly_added, "", CloudLibraryFilter::New,
        CloudLibrarySort::Publisher, 20);
    assert(new_only.items.size() == 1);
    assert(new_only.items[0].title_id == "2");

    auto recent_order = buildCloudLibraryViewModel(
        library, {library[2], library[0]}, {}, "", CloudLibraryFilter::All,
        CloudLibrarySort::RecentFirst, 20);
    assert(recent_order.items.size() == library.size());
    assert(recent_order.items[0].title_id == "2");
    assert(recent_order.items[1].title_id == "3");
    // Search spans tabs. Store IDs remain searchable before the first cover arrives.
    auto global = buildCloudLibraryViewModel(
        library, recent, newly_added, "moJAng", CloudLibraryFilter::Recent,
        CloudLibrarySort::Title);
    assert(global.total_matches == 1 && global.items.front().title_id == "2");

    // Normalized sort keys must keep ties stable and preserve displayed case.
    auto mixed = std::vector<CloudTitle>{
        title("idA", "星空 Game", "STUDIO"),
        title("IDB", "星空 game", "Studio"),
        title("IdA", "A duplicate", "Publisher"),
        title("idC", "Other", "Abc"),
    };
    mixed[1].is_recent = true;
    auto sorted = buildCloudLibraryViewModel(
        mixed, {mixed[2]}, {}, "", CloudLibraryFilter::All, CloudLibrarySort::Publisher);
    assert(sorted.total_matches == 3 && sorted.items[0].title_id == "idC");
    assert(sorted.items[1].title_id == "idA" && sorted.items[1].name == "星空 Game");
    assert(sorted.items[1].is_recent && sorted.items[2].is_recent);
    assert(sorted.items[2].title_id == "IDB");
    auto spanning = buildCloudLibraryViewModel(
        mixed, {}, {}, "空 GAME studio", CloudLibraryFilter::New, CloudLibrarySort::Title, 0);
    assert(spanning.total_matches == 2 && spanning.items.empty());
    auto duplicate = buildCloudLibraryViewModel(
        mixed, {}, {}, "duplicate", CloudLibraryFilter::Recent, CloudLibrarySort::Title);
    assert(duplicate.total_matches == 1 && duplicate.items.front().title_id == "IdA");
    auto flags = buildCloudLibraryViewModel(
        mixed, {mixed[2]}, {}, "", CloudLibraryFilter::Recent, CloudLibrarySort::RecentFirst);
    assert(flags.items.size() == 2 && flags.items[0].title_id == "idA");
    assert(flags.items[1].title_id == "IDB");

    auto second_target = title("alt", "Other edition", "Studio");
    second_target.product_id = "1";
    auto by_id = buildCloudLibraryViewModel(
        {library[1], library[1], second_target, {}}, recent, {}, "1",
        CloudLibraryFilter::New, CloudLibrarySort::Title);
    assert(by_id.items.size() == 2 && by_id.items[0].is_recent);
    assert(!by_id.items[1].is_recent);
    auto update = title("store", "新名称", "Publisher");
    update.product_id = "1";
    update.image_url = "https://example.test/image.jpg";
    lunar::ui::applyCloudMetadata(by_id.items.front(), update);
    assert(by_id.items.front().title_id == "1" && by_id.items.front().is_recent);
    assert(by_id.items.front().name == "新名称");
    assert(by_id.items.front().image_url == update.image_url);
    update.product_id = "stray";
    lunar::ui::applyCloudMetadata(by_id.items.back(), update);
    assert(by_id.items.back().name == "Other edition");

    using lunar::ui::cloudPageFor;
    using lunar::ui::kCloudPageSize;
    static_assert(kCloudPageSize == 12);
    const auto empty = cloudPageFor(0, 4);
    assert(empty.count == 0 && empty.begin == empty.end);
    assert(!empty.hasNext() && !empty.hasPrevious() && empty.focusSlot(8) == 0);
    for (size_t total = 1; total <= 2049; ++total) {
        size_t cursor = 0;
        for (size_t i = 0; cursor < total; ++i) {
            const auto page = cloudPageFor(total, i);
            assert(page.begin == cursor && page.end <= total && page.end > page.begin);
            assert(page.end - page.begin <= kCloudPageSize);
            assert(page.hasNext() == (page.end < total) && page.hasPrevious() == (i != 0));
            assert(page.focusSlot(11) == page.end - page.begin - 1);
            assert(page.focusSlot(0) == 0);
            cursor = page.end;
        }
        const auto last = cloudPageFor(total, 99999);
        assert(last.end == total && !last.hasNext());
        assert(last.index + 1 == last.count);
    }
    assert(cloudPageFor(26, 2).focusSlot(7) == 1);


    std::cout << "cloud library model tests passed\n";
    return 0;
}
