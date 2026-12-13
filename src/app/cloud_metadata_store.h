#pragma once

#include "../api/xbox_api_client.h"
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <map>
#include <string_view>

namespace lunar::app::cloud_cache {

// Caller serializes load, append and sign-out. Each page adds one batch to a
// two-segment journal. No directory scan or per-page full-library rewrite.
using Metadata = std::map<std::string, api::CloudTitle>;

inline void fillMissingMetadata(api::CloudTitle& title, const Metadata& metadata) {
    const auto it = metadata.find(title.product_id);
    if (it == metadata.end()) return;
    const auto& item = it->second;
    if ((title.name.empty() || title.name == title.title_id || title.name == title.product_id) &&
        !item.name.empty()) title.name = item.name;
    if (title.publisher.empty()) title.publisher = item.publisher;
    if (title.image_url.empty()) title.image_url = item.image_url;
}

namespace metadata_detail {
constexpr size_t segment_limit = 2 * 1024 * 1024;
constexpr size_t record_limit = 4096;
constexpr size_t title_limit = 4096;
constexpr int64_t lifetime = 30 * 24 * 60 * 60;

inline bool valid(std::string_view value) {
    return value.size() <= record_limit &&
           value.find_first_of("\t\r\n\0", 0, 4) == std::string_view::npos;
}

inline std::string prefix(const std::string& owner, const std::string& locale) {
    // A decimal cloud_cache::ownerKey is required. No raw account identifiers.
    if (owner.empty() || owner.size() > 20 || owner.find_first_not_of("0123456789") != owner.npos ||
        locale.empty() || locale.size() > 32 || !valid(locale)) return {};
    return "1\t" + owner + "\t" + locale + "\t";
}

inline std::string cover(std::string_view url) {
    if (!valid(url) || url.substr(0, 8) != "https://" || url.find('@') != url.npos) return {};
    // Store full-size Store artwork IDs. The poster worker adds its own size.
    // Never persist query strings, fragments or credentials.
    constexpr std::string_view store = "https://store-images.s-microsoft.com/";
    if (url.substr(0, store.size()) == store) url = url.substr(0, url.find_first_of("?#"));
    if (url.find_first_of("?#") != url.npos) return {};
    return std::string(url);
}

// Detect torn or damaged rows independently so adjacent pages remain usable.
inline uint32_t checksum(std::string_view row) {
    uint32_t hash = 2166136261U;
    for (unsigned char byte : row) hash = (hash ^ byte) * 16777619U;
    return hash;
}

inline void readRow(std::string_view row, const std::string& key, int64_t now, Metadata& out) {
    if (row.size() > record_limit || row.substr(0, key.size()) != key) return;
    const auto end = row.rfind('\t');
    if (end < key.size() || row.substr(end + 1) != std::to_string(checksum(row.substr(0, end)))) return;
    row = row.substr(key.size(), end - key.size());
    std::string_view fields[4]; // UTC seconds, product ID, name, publisher
    for (auto& field : fields) {
        const auto sep = row.find('\t');
        if (sep == row.npos) return;
        field = row.substr(0, sep);
        if (!valid(field)) return;
        row.remove_prefix(sep + 1);
    }
    int64_t saved = 0;
    const auto stop = fields[0].data() + fields[0].size();
    const auto date = std::from_chars(fields[0].data(), stop, saved);
    if (date.ec != std::errc{} || date.ptr != stop || saved <= 0 ||
        saved > now || now - saved >= lifetime || fields[1].empty()) return;
    std::string id(fields[1]);
    auto& item = out[id];
    item.product_id = id;
    if (item.name.empty()) item.name = fields[2];
    if (item.publisher.empty()) item.publisher = fields[3];
    if (item.image_url.empty()) item.image_url = cover(row);
}
} // namespace metadata_detail

inline Metadata loadMetadata(const std::string& path, const std::string& owner,
                             const std::string& locale, int64_t now = std::time(nullptr)) {
    using namespace metadata_detail;
    Metadata out;
    const auto key = prefix(owner, locale);
    if (key.empty() || path.empty()) return out;
    for (const auto& file : {path, path + ".prev"}) {
        if (out.size() == title_limit) break;
        auto* input = std::fopen(file.c_str(), "rb");
        if (!input) continue;
        const auto len = std::fseek(input, 0, SEEK_END) == 0 ? std::ftell(input) : -1L;
        if (len <= 0 || static_cast<size_t>(len) > segment_limit) {
            std::fclose(input);
            continue;
        }
        std::rewind(input);
        std::string bytes(static_cast<size_t>(len), '\0');
        const auto count = std::fread(bytes.data(), 1, bytes.size(), input);
        std::fclose(input);
        // Read backwards. More recent fields win, even across a rotation.
        std::string_view rows(bytes.data(), count);
        auto end = rows.rfind('\n');
        while (end != rows.npos && end > 0 && out.size() < title_limit) {
            const auto begin = rows.rfind('\n', end - 1);
            if (begin == rows.npos) break;
            readRow(rows.substr(begin + 1, end - begin - 1), key, now, out);
            end = begin;
        }
    }
    return out;
}

inline bool appendMetadata(const std::string& path, const std::string& owner,
                           const std::string& locale, const std::vector<api::CloudTitle>& updates,
                           int64_t now = std::time(nullptr)) {
    using namespace metadata_detail;
    const auto key = prefix(owner, locale);
    if (key.empty() || path.empty() || now <= 0) return false;
    const auto header = key + std::to_string(now) + "\t";
    std::string batch = "\n"; // delimit even a preceding interrupted append
    for (const auto& item : updates) {
        if (item.product_id.empty() || !valid(item.product_id)) continue;
        const std::string name = valid(item.name) && item.name != item.title_id &&
            item.name != item.product_id ? item.name : "";
        const std::string publisher = valid(item.publisher) ? item.publisher : "";
        const auto url = cover(item.image_url);
        if (name.empty() && publisher.empty() && url.empty()) continue;
        auto row = header + item.product_id + "\t" + name + "\t" + publisher + "\t" + url;
        row += "\t" + std::to_string(checksum(row));
        if (row.size() > record_limit) continue;
        if (batch.size() + row.size() + 1 > segment_limit) return false;
        batch += row + "\n";
    }
    if (batch.size() == 1) return true;
    auto* file = std::fopen(path.c_str(), "ab");
    if (!file) return false;
    const auto len = std::fseek(file, 0, SEEK_END) == 0 ? std::ftell(file) : -1L;
    if (len < 0) {
        std::fclose(file);
        return false;
    }
    if (static_cast<size_t>(len) > segment_limit - batch.size()) {
        std::fclose(file);
        const auto previous = path + ".prev";
        std::remove(previous.c_str());
        if (std::rename(path.c_str(), previous.c_str()) != 0) return false;
        file = std::fopen(path.c_str(), "ab");
        if (!file) return false;
    }
    const bool written = std::fwrite(batch.data(), 1, batch.size(), file) == batch.size();
    return std::fclose(file) == 0 && written;
}

inline void clearMetadata(const std::string& path) {
    if (path.empty()) return;
    std::remove(path.c_str());
    std::remove((path + ".prev").c_str());
}

} // namespace lunar::app::cloud_cache
