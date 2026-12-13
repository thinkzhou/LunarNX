// Compile with the real XboxApiClient and cJSON. Only the transport is stubbed.
// Timings include body copies, parsing, merging and destruction, no network or I/O.
#include "../src/api/xbox_api_client.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
std::string library, recent, added, products;
int gets, posts;
using Headers = std::map<std::string, std::string>;

void fixture(int n) {
    library = R"({"results":[)";
    recent = "[";
    added = "[";
    products = R"({"Products":{)";
    for (int i = 0; i < n; ++i) {
        const std::string id = std::to_string(1000000 + i);
        const std::string game = "{\"titleId\":\"LAUNCH-" + id +
            "\",\"details\":{\"productId\":\"SKU-" + id +
            "\",\"supportedInputTypes\":[\"controller\"]}}";
        if (i) library += ",";
        library += game;
        if (i < 25) recent += (i ? "," : "") + game;
        if (i >= 25 && i < 60) {
            if (i != 25) added += ",";
            added += "{\"id\":\"SKU-" + id + "\"}";
        }
        if (i < 80) {
            if (i) products += ",";
            products += "\"SKU-" + id + "\":{\"ProductTitle\":\"Title " + id +
                "\",\"PublisherName\":\"Studio\",\"Image_Poster\":{\"URL\":\"//cdn.invalid/" +
                id + ".jpg\"}}";
        }
    }
    library += "]}";
    recent += "]";
    added += "]";
    products += "}}";
}

template<class F>
void measure(int n, const char* name, F fn) {
    using Clock = std::chrono::steady_clock;
    std::vector<double> ms;
    for (int i = -5; i < 60; ++i) {
        gets = posts = 0;
        auto start = Clock::now();
        fn();
        auto time = std::chrono::duration<double, std::milli>(Clock::now()-start);
        if (i >= 0) ms.push_back(time.count());
    }
    std::sort(ms.begin(), ms.end());
    std::printf("%d,%zu,%s,%.3f,%.3f,%d,%d\n",
                n, library.size(), name, (ms[29]+ms[30])/2, ms[56], gets, posts);
}
}

namespace lunar::api {
HttpClient::HttpClient() = default;
HttpClient::~HttpClient() = default;
HttpResponse HttpClient::get(const std::string& url, const Headers&, CancelCallback) {
    ++gets;
    HttpResponse r;
    r.status_code = 200;
    if (url == "http://mock/v2/titles") r.body = library;
    else if (url == "http://mock/v2/titles/mru?mr=25") r.body = recent;
    else if (url.find("http://mock/sigls/") == 0) r.body = added;
    else std::abort();
    return r;
}
HttpResponse HttpClient::post(const std::string&, const std::string& payload,
                              const Headers&, CancelCallback) {
    ++posts;
    assert(std::count(payload.begin(), payload.end(), ',') == 79);
    HttpResponse r;
    r.status_code = 200;
    r.body = products;
    return r;
}
HttpResponse HttpClient::del(const std::string&, const Headers&, CancelCallback) {
    std::abort();
}
}

int main() {
    using namespace lunar::api;
    HttpClient http;
    XboxApiClient api(http, {}, {}, {});
    api.setBaseUrl("http://mock");
    api.setCatalogBaseUrl("http://mock");
    std::puts("titles,v2_bytes,scenario,p50_ms,p95_ms,gets,posts");
    for (int n : {1000, 3000}) {
        fixture(n);
        measure(n, "v2", [&] {
            auto titles = api.getCloudTitles();
            assert(titles.size() == size_t(n) && gets == 1 && posts == 0);
        });
        measure(n, "full", [&] {
            std::vector<CloudTitle> history, fresh;
            auto titles = api.getHydratedCloudLibrary(&history, &fresh);
            assert(titles.size() == size_t(n) && history.size() == 25 && fresh.size() == 35);
            assert(history[0].name == "Title 1000000" && fresh[0].name == "Title 1000025");
            assert(gets == 3 && posts == 1);
        });
    }
}
