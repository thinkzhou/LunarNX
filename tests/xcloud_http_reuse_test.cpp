// Run with tests/xcloud_http_reuse_test.py. Both paths use the real HTTP client.
#include "../src/api/xbox_api_client.h"

#include <chrono>
#include <iostream>

int main(int argc, char** argv) {
    using namespace lunar::api;
    using Clock = std::chrono::steady_clock;
    if (argc != 3) return 2;
    const std::string origin = argv[1];
    const bool reuse = std::string(argv[2]) == "reuse";
    HttpClient client; // Initialize libcurl before timing either mode.
    if (std::string(argv[2]) == "limits") {
        // The poster limit applies to decoded bytes, including gzip responses.
        constexpr size_t cap = 1024 * 1024;
        if (client.get(origin + "/over").body.size() != cap + 1) return 1;
        client.setResponseLimitBytes(cap);
        auto exact = client.get(origin + "/exact");
        if (exact.network_error || exact.body.size() != cap) return 1;
        for (auto path : {"/over", "/gzip", "/truncated"}) {
            auto response = client.get(origin + path);
            if (!response.network_error || response.body.size() > cap) return 1;
        }
        return 0;
    }
    const auto start = Clock::now();
    for (int page = 0; page < 10; ++page) {
        std::vector<CloudTitle> cards;
        for (int slot = 0; slot < 12; ++slot) {
            auto id = std::to_string(page * 12 + slot);
            cards.push_back({"launch" + id, "SKU" + id, "", "", ""});
        }
        auto updates = reuse
            ? XboxApiClient::fetchCloudPageMetadataWithClient(client, cards, "en-US", {}, origin)
            : XboxApiClient::fetchCloudPageMetadata(cards, "en-US", {}, origin);
        if (updates.size() != cards.size()) return 1;
        for (const auto& item : updates) {
            if (item.name != "Game " + item.product_id ||
                item.title_id != "launch" + item.product_id.substr(3)) return 1;
        }
    }
    std::cout << std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
