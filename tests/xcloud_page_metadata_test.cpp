// Offline test. Build from the repository root:
// cc -c lib/cJSON.c -o /tmp/lunar-cJSON.o
// c++ -std=c++17 -Ilib tests/xcloud_page_metadata_test.cpp src/api/xbox_api_client.cpp /tmp/lunar-cJSON.o -o /tmp/xcloud-page && /tmp/xcloud-page
#include "../src/api/xbox_api_client.h"
#include "../src/app/cloud_library_cache.h"

#include <cassert>
#include <cstdlib>
#include <iostream>

using lunar::api::CloudTitle;
using lunar::api::XboxApiClient;

namespace {

using Headers = std::map<std::string, std::string>;
int posts = 0, gets = 0;
bool interrupted = false;
std::string new_ids = "[]";
std::string mru = R"([{"titleId":"first","productId":"shared"}])";
std::string request;
std::string endpoint;
Headers headers;
std::string response;
std::string library;
bool cancel_during_post = false;
bool cancelled = false;

} // namespace

// Replace only the network layer. Use the production payload builder, JSON
// parser, ID matching and merge logic. No account token or network required.
namespace lunar::api {

HttpClient::HttpClient() = default;
HttpClient::~HttpClient() = default;
HttpResponse HttpClient::get(const std::string& url, const Headers&, CancelCallback) {
    ++gets;
    assert(!library.empty());
    HttpResponse result;
    result.status_code = 200;
    if (url == "http://mock/v2/titles") {
        result.body = library;
        result.network_error = interrupted;
    } else if (url == "http://mock/v2/titles/mru?mr=25") {
        result.body = mru;
    } else {
        assert(url.find("http://mock/sigls/") == 0);
        result.body = new_ids;
    }
    return result;
}
HttpResponse HttpClient::del(const std::string&, const Headers&, CancelCallback) {
    std::abort();
}
HttpResponse HttpClient::post(const std::string& url, const std::string& body,
                              const Headers& sent, CancelCallback cancel) {
    ++posts;
    endpoint = url;
    request = body;
    headers = sent;
    if (cancel_during_post) {
        cancelled = true;
        assert(cancel && cancel());
    }
    HttpResponse result;
    result.status_code = 200;
    result.body = response;
    return result;
}

} // namespace lunar::api

int main() {
    auto lookup = XboxApiClient::fetchCloudPageMetadata;
    const CloudTitle complete{"ready", "SKU-1", "Ready", "https://cover", "Studio"};
    const CloudTitle missing{"launch", "sku-2", "launch", "", "Studio", true};
    const CloudTitle no_product{"x", "", "Bare", "", ""};
    const CloudTitle second{"other", "SKU-3", "other", "https://old", ""};
    assert(!XboxApiClient::needsCloudMetadata(complete));
    assert(!XboxApiClient::needsCloudMetadata(no_product));
    assert(XboxApiClient::needsCloudMetadata(missing));
    assert(XboxApiClient::needsCloudMetadata(second));
    assert(lookup({complete, no_product}, "zh-CN", {}, {}).empty());
    assert(lookup({missing}, "zh-CN", [] { return true; }, {}).empty());
    assert(posts == 0);

    response = R"({"Products":{
      "SKU-3":{"ProductTitle":"同名","PublisherName":"Publisher"},
      "SKU-2":{"ProductTitle":"同名","XCloudTitleId":"wrong","Image_Poster":{"URL":"//cdn/p.jpg"}},
      "STRAY":{"ProductTitle":"Unexpected","XCloudTitleId":"id"}
    }})";
    const auto updates = lookup({complete, missing, second, missing, no_product},
                                "zh-CN", {}, "http://mock");
    assert(posts == 1);
    assert(endpoint == "http://mock/v3/products?market=US&language=zh-CN&hydration=RemoteLowJade0");
    assert(headers.at("Accept-Language") == "zh-CN" && !headers.count("Authorization"));
    assert(request == R"({"Products":["SKU-2","SKU-3"]})");
    assert(updates.size() == 2);
    for (auto& t : updates) {
        assert(t.name == "同名");
        if (t.product_id == "sku-2") {
            assert(t.title_id == "launch" && t.is_recent && t.publisher == "Studio");
            assert(t.image_url == "https://cdn/p.jpg");
        } else {
            assert(t.product_id == "SKU-3" && t.title_id == "other");
            assert(t.publisher == "Publisher" && t.image_url == "https://old");
        }
    }
    assert(missing.name == "launch" && missing.image_url.empty());

    // A stale success should never escape the API after navigating away.
    cancel_during_post = true;
    assert(lookup({missing}, "en-US", [] { return cancelled; }, {}).empty());
    assert(posts == 2 && cancelled);
    cancel_during_post = false;

    std::vector<CloudTitle> many(50, missing);
    for (size_t i = 0; i < many.size(); ++i) many[i].product_id = "P" + std::to_string(i);
    response = "not JSON";
    assert(lookup(many, "", {}, {}).empty());
    assert(posts == 3 && headers.at("Accept-Language") == "en-US");
    assert(request.find("\"P19\"") != std::string::npos);
    assert(request.find("\"P20\"") == std::string::npos);

    // A full refresh still budgets 80 products. Two targets with the same
    // product ID must retain their individual launch IDs, including in MRU.
    library = R"([{"titleId":"first","productId":"shared"},{"titleId":"second","productId":"shared"})";
    for (int i = 0; i < 82; ++i) {
        library += ",{\"titleId\":\"launch" + std::to_string(i) +
                   "\",\"productId\":\"item" + std::to_string(i) + "\"}";
    }
    library += "]";
    response = R"({"Products":{"SHARED":{"ProductTitle":"Example","titleId":"wrong"}}})";
    lunar::api::HttpClient http;
    XboxApiClient api(http, {}, {}, {});
    api.setBaseUrl("http://mock");
    api.setCatalogBaseUrl("http://mock");
    std::vector<CloudTitle> recent;
    new_ids = R"([{"id":"UNRELATED-SKU"},{"id":"ITEM78"}])";
    bool complete_library = false;
    const auto all = api.getHydratedCloudLibrary(&recent, nullptr, {}, &complete_library);
    assert(complete_library && gets == 3);
    assert(request.find("UNRELATED-SKU") == std::string::npos);
    assert(posts == 4 && all.size() == 84);
    assert(request.find("\"ITEM78\"") != std::string::npos);
    assert(request.find("\"ITEM79\"") == std::string::npos);
    assert(all[0].name == "Example" && all[1].name == "Example");
    assert(all[0].title_id != all[1].title_id);
    assert(recent.size() == 1 && recent.front().title_id == "first");
    assert(recent.front().is_recent && recent.front().name == "Example");

    // Invalid auxiliary data may preserve membership, never a stale target.
    const auto saved_mru = mru;
    const auto saved_new = new_ids;
    recent.push_back({"deleted", "SHARED", "Removed sibling", "", ""});
    std::vector<CloudTitle> added{{"old-id", "ITEM78", "Old name", "", ""}, {"gone", "ABSENT", "", "", ""}};
    mru = "{";
    new_ids = "{}";
    api.getHydratedCloudLibrary(&recent, &added, {}, &complete_library, true);
    assert(complete_library && recent.size() == 1 && recent[0].title_id == "first");
    assert(added.size() == 1 && added[0].title_id == "launch78" && added[0].name != "Old name");
    mru = R"({"results":[]})";
    new_ids = "[]";
    api.getHydratedCloudLibrary(&recent, &added, {}, &complete_library, true);
    assert(complete_library && recent.empty() && added.empty());
    mru = saved_mru;
    new_ids = saved_new;

    // On refresh, a damaged response must not replace a complete snapshot,
    // or cause a chain of MRU/feed/store requests whose results will be discarded.
    const auto full_body = library;
    for (const auto& payload : {full_body.substr(0, full_body.size() - 5), std::string("[]"), full_body}) {
        interrupted = payload == full_body;
        library = payload;
        const int before = gets + posts;
        auto rejected = api.getHydratedCloudLibrary(&recent, nullptr, {}, &complete_library, true);
        assert(!complete_library && rejected.empty() && recent.empty() && gets + posts == before + 1);
        auto temporary = api.getHydratedCloudLibrary(&recent, nullptr, {}, &complete_library);
        assert(!complete_library && !temporary.empty());
    }
    const int before = gets + posts;
    assert(api.getHydratedCloudLibrary(nullptr, nullptr, [] { return true; }).empty());
    assert(gets + posts == before);

    namespace cache = lunar::app::cloud_cache;
    cJSON* root = cJSON_CreateObject();
    const auto owner = cache::ownerKey("test-account");
    assert(!cache::belongsTo(root, owner));
    cJSON_AddStringToObject(root, "owner", owner.c_str());
    assert(cache::belongsTo(root, owner) && !cache::belongsTo(root, cache::ownerKey("other")));
    assert(!cache::belongsTo(root, cache::ownerKey("")));
    cJSON* items = cJSON_AddArrayToObject(root, "library");
    cache::appendCloudTitleJson(items, complete);
    cache::appendCloudTitleJson(items, {"", "P2", "P2", "", ""});
    cache::appendCloudTitleJson(items, {});
    const auto restored = cache::parseCloudTitleArray(items);
    assert(restored.size() == 2 && restored[1].product_id == "P2");
    assert(restored[1].title_id.empty() && XboxApiClient::needsCloudMetadata(restored[1]));
    cJSON_Delete(root);

    std::cout << "xCloud page metadata tests passed\n";
}
