#pragma once

#include "../api/xbox_api_client.h"
#include <cJSON.h>
#include <cstdint>
#include <utility>

namespace lunar::app::cloud_cache {

// Stable local partition key only. Do not store the Xbox user hash or a token
// in the library. A missing account key must not match legacy unscoped files.
inline std::string ownerKey(const std::string& user_hash) {
    if (user_hash.empty()) return {};
    uint64_t value = 14695981039346656037ULL;
    for (unsigned char byte : user_hash) {
        value ^= byte;
        value *= 1099511628211ULL;
    }
    return std::to_string(value);
}

inline bool belongsTo(cJSON* root, const std::string& owner) {
    const auto* field = cJSON_GetObjectItem(root, "owner");
    return !owner.empty() && cJSON_IsString(field) && field->valuestring &&
           owner == field->valuestring;
}

inline void appendCloudTitleJson(cJSON* arr, const api::CloudTitle& title) {
    if (!arr) return;
    cJSON* obj = cJSON_CreateObject();
    if (!obj) return;
    cJSON_AddStringToObject(obj, "title_id", title.title_id.c_str());
    cJSON_AddStringToObject(obj, "product_id", title.product_id.c_str());
    cJSON_AddStringToObject(obj, "name", title.name.c_str());
    cJSON_AddStringToObject(obj, "image_url", title.image_url.c_str());
    cJSON_AddStringToObject(obj, "publisher", title.publisher.c_str());
    cJSON_AddBoolToObject(obj, "is_recent", title.is_recent);
    cJSON_AddItemToArray(arr, obj);
}

inline std::vector<api::CloudTitle> parseCloudTitleArray(cJSON* arr) {
    std::vector<api::CloudTitle> out;
    if (!arr || !cJSON_IsArray(arr)) return out;
    const int n = cJSON_GetArraySize(arr);
    out.reserve(static_cast<size_t>(n));
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, arr) {
        api::CloudTitle title;
        cJSON* v;
        if ((v = cJSON_GetObjectItem(item, "title_id")) && cJSON_IsString(v) && v->valuestring)
            title.title_id = v->valuestring;
        if ((v = cJSON_GetObjectItem(item, "product_id")) && cJSON_IsString(v) && v->valuestring)
            title.product_id = v->valuestring;
        if ((v = cJSON_GetObjectItem(item, "name")) && cJSON_IsString(v) && v->valuestring)
            title.name = v->valuestring;
        if ((v = cJSON_GetObjectItem(item, "image_url")) && cJSON_IsString(v) && v->valuestring)
            title.image_url = v->valuestring;
        if ((v = cJSON_GetObjectItem(item, "publisher")) && cJSON_IsString(v) && v->valuestring)
            title.publisher = v->valuestring;
        if ((v = cJSON_GetObjectItem(item, "is_recent")) && cJSON_IsBool(v))
            title.is_recent = cJSON_IsTrue(v);
        if (!title.title_id.empty() || !title.product_id.empty()) out.push_back(std::move(title));
    }
    return out;
}

} // namespace lunar::app::cloud_cache
