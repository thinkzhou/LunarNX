// Run with tests/xcloud_http_reuse_test.py. Both paths use the real HTTP client.
#include "../src/api/xbox_api_client.h"
#include "../src/app/cloud_metadata_store.h"

#include <chrono>
#include <iostream>

int main(int argc, char** argv) {
    using namespace lunar::api;
    using Clock = std::chrono::steady_clock;
    if (argc != 3) return 2;
    const std::string origin = argv[1];
    namespace cache = lunar::app::cloud_cache;
    const std::string mode = argv[2];
    const bool reuse = mode != "fresh";
    const bool restore = mode == "restore";
    const std::string path = std::string(argv[0]) + ".meta";
    const auto saved = restore ? cache::loadMetadata(path, "412", "en-US") : cache::Metadata{};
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
        client.setTransferTimeoutMs(150);
        if (!client.post(origin + "/stalled", "{}").network_error) return 1;
        return 0;
    }
    const auto start = Clock::now();
    for (int page = 0; page < 10; ++page) {
        std::vector<CloudTitle> cards;
        for (int slot = 0; slot < 12; ++slot) {
            auto id = std::to_string(page * 12 + slot);
            cards.push_back({"launch" + id, "SKU" + id, "", "", ""});
            if (restore) {
                auto& item = cards.back();
                cache::fillMissingMetadata(item, saved);
                if (item.name != "Game SKU" + id || item.title_id != "launch" + id ||
                    XboxApiClient::needsCloudMetadata(item)) return 1;
            }
        }
        auto updates = reuse
            ? XboxApiClient::fetchCloudPageMetadataWithClient(client, cards, "en-US", {}, origin)
            : XboxApiClient::fetchCloudPageMetadata(cards, "en-US", {}, origin);
        if (restore) {
            if (!updates.empty()) return 1;
            continue;
        }
        if (updates.size() != cards.size()) return 1;
        if (mode == "persist" && !cache::appendMetadata(path, "412", "en-US", updates)) return 1;
        for (const auto& item : updates) {
            if (item.name != "Game " + item.product_id ||
                item.title_id != "launch" + item.product_id.substr(3)) return 1;
        }
    }
    std::cout << std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
