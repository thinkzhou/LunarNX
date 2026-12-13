// c++ -std=c++17 -O2 tests/xcloud_metadata_store_test.cpp -o /tmp/xcloud-meta && /tmp/xcloud-meta
#include "../src/app/cloud_metadata_store.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using namespace lunar::app::cloud_cache;
using lunar::api::CloudTitle;
using Clock = std::chrono::steady_clock;

int main() {
    char directory[] = "./xcloud-meta-test-XXXXXX";
    if (!mkdtemp(directory)) return 1;
    const std::string path = std::string(directory) + "/pages.meta";
    const std::string owner = "321", locale = "zh-CN";
    constexpr int64_t now = 1750000000;
    const CloudTitle first{"launch-private", "SKU", "游戏名称",
        "https://store-images.s-microsoft.com/image?w=240&token=SECRET", "Studio", true};
    const CloudTitle other{"placeholder", "OTHER", "placeholder", "https://cdn.invalid/a?token=SECRET", "Pub"};
    assert(!appendMetadata(path, "", locale, {first}, now));
    assert(!appendMetadata(path, owner, "", {first}, now));
    assert(!fs::exists(path));
    assert(appendMetadata(path, owner, locale, {first, other}, now));
    assert(loadMetadata(path, "123", locale, now).empty());
    assert(loadMetadata(path, owner, "en-US", now).empty());
    assert(loadMetadata(path, owner, locale, now - 1).empty());
    assert(loadMetadata(path, owner, locale, now + 30 * 86400).empty());
    {
        std::ifstream f(path);
        std::string raw(std::istreambuf_iterator<char>{f}, {});
        for (auto secret : {"launch-private", "placeholder", "SECRET"})
            assert(raw.find(secret) == raw.npos);
        auto data = loadMetadata(path, owner, locale, now);
        assert(data.size() == 2 && data.at("SKU").image_url == "https://store-images.s-microsoft.com/image");
        assert(data.at("OTHER").publisher == "Pub" && data.at("OTHER").image_url.empty());
        CloudTitle current{"REAL", "SKU", "REAL", "", "Live studio"};
        fillMissingMetadata(current, data);
        assert(current.name == first.name && current.publisher == "Live studio");
        assert(current.title_id == "REAL" && !current.is_recent);
        current.title_id.clear();
        current.name = "Live name";
        fillMissingMetadata(current, data);
        assert(current.name == "Live name" && current.title_id.empty());
        // Checksum damage in one row must not spoil subsequent rows.
        raw.at(raw.find("Studio")) = 'X';
        std::ofstream(path, std::ios::trunc) << raw;
        data = loadMetadata(path, owner, locale, now);
        assert(data.size() == 1 && data.count("OTHER"));
    }
    assert(appendMetadata(path, owner, locale, {first}, now));
    auto changed = first;
    changed.name = "Interrupted";
    assert(appendMetadata(path, owner, locale, {changed}, now));
    fs::resize_file(path, fs::file_size(path) - 8);
    assert(appendMetadata(path, owner, locale, {other}, now));
    assert(loadMetadata(path, owner, locale, now).at("SKU").name == first.name);

    // Force rotation and simulate losing the new segment before its first flush.
    fs::resize_file(path, metadata_detail::segment_limit);
    changed.name = "New name";
    assert(appendMetadata(path, owner, locale, {changed}, now));
    assert(loadMetadata(path, owner, locale, now).at("SKU").name == changed.name);
    fs::remove(path);
    assert(loadMetadata(path, owner, locale, now).at("SKU").name == first.name);
    clearMetadata(path);
    assert(!fs::exists(path) && !fs::exists(path + ".prev"));

    // 250 distinct pages. Each append includes opening and closing the file.
    std::vector<double> writes, reads;
    std::vector<CloudTitle> library;
    for (int i = 0; i < 3000; i += 12) {
        std::vector<CloudTitle> page;
        for (int j = 0; j < 12; ++j) {
            auto number = std::to_string(1000000 + i + j);
            page.push_back({"ID" + number, "SKU" + number, "游戏 " + number,
                "https://store-images.s-microsoft.com/image/" + number, "Publisher"});
            library.push_back({"ID" + number, "SKU" + number, "ID" + number, "", ""});
        }
        auto start = Clock::now();
        assert(appendMetadata(path, owner, locale, page, now));
        writes.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    }
    for (int i = -1; i < 41; ++i) {
        auto copy = library;
        auto start = Clock::now();
        auto data = loadMetadata(path, owner, locale, now + 1);
        for (auto& title : copy) fillMissingMetadata(title, data);
        if (i >= 0) reads.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        assert(data.size() == 3000);
        for (const auto& title : copy)
            assert(!title.image_url.empty() && title.name != title.title_id && !title.publisher.empty());
    }
    std::sort(writes.begin(), writes.end());
    std::sort(reads.begin(), reads.end());
    std::cout << "sku=3000 bytes=" << fs::file_size(path)
              << " append12_ms_p50=" << (writes[124]+writes[125])/2 << " p95=" << writes[237]
              << " reload_and_fill_ms_p50=" << reads[20] << " p95=" << reads[38] << '\n';
    std::vector<CloudTitle> overflow;
    for (int i = 0; i < 1097; ++i) {
        overflow.push_back({"", "NEW" + std::to_string(i), "new", "", ""});
    }
    assert(appendMetadata(path, owner, locale, overflow, now));
    const auto capped = loadMetadata(path, owner, locale, now);
    assert(capped.size() == 4096 && !capped.count("SKU1000000") && capped.count("NEW1096"));
    clearMetadata(path);
    fs::remove(directory);
}
