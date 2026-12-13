// Invoked by xcloud_latency_test.py with a synthetic account and loopback URLs.
#include "xbox_api_client.h"
#ifdef LUNARNX_TEST_CLOUD_WORKERS
#include "../platform/network_worker.h"
#endif

#include <atomic>
#include <cassert>
#include <chrono>
#include <fstream>
#include <functional>
#include <iostream>
#include <thread>

int main(int argc, char** argv) {
    using namespace lunar::api;
    using Clock = std::chrono::steady_clock;
    if (argc != 5) return 2;
    const std::string origin = argv[1], scenario = argv[2], mode = argv[3];
    if (origin.rfind("http://127.0.0.1:", 0) != 0) return 2;
    const bool refresh = scenario == "cached_504" || scenario == "cached_ok";
    const bool interrupt = scenario == "cancel" || scenario == "cancel_after_first";
    const bool partial = scenario == "invalid" || scenario == "truncated";
    const bool parallel = mode != "serial";
    const bool progressive = mode == "progressive";
    HttpClient http;
    XboxApiClient api(http, {}, {}, "loopback-test");
    api.setBaseUrl(origin);
    api.setCatalogBaseUrl(origin);
    api.setCatalogLanguage("zh-CN");

    // Cancel either on receipt of the first GET or inside the callback. A
    // separate gated test holds both feeds until the callback signals them.
    std::atomic<bool> stop{false};
    auto cancelled = [&] {
        return stop.load() || (scenario == "cancel" && std::ifstream(argv[4]).good());
    };
    std::vector<CloudTitle> recent, fresh;
    bool complete = false;
    int previews = 0;
    Clock::time_point first;
#ifdef XCLOUD_PROGRESSIVE
    const auto caller = std::this_thread::get_id();
    auto publish = [&](const std::vector<CloudTitle>& titles) {
        first = Clock::now();
        assert(std::this_thread::get_id() == caller && !cancelled());
        ++previews;
        assert(previews == 1 && titles.size() == 3000);
        assert(titles.front().title_id == "LAUNCH-1000000");
        assert(titles.front().product_id == "SKU-1000000");
        assert(titles.back().title_id == "LAUNCH-1002999");
        assert(titles.front().image_url.empty());
        if (scenario == "cancel_after_first") stop.store(true);
        if (scenario == "gated") std::ofstream(argv[4]) << "ready";
    };
#endif
    const auto start = Clock::now();
#ifdef XCLOUD_SERIAL_BASELINE
    assert(!parallel);
    auto titles = api.getHydratedCloudLibrary(&recent, &fresh, cancelled, &complete, refresh);
#elif defined(XCLOUD_PROGRESSIVE)
    std::function<void(const std::vector<CloudTitle>&)> callback;
    if (progressive) callback = publish;
    auto titles = api.getHydratedCloudLibrary(&recent, &fresh, cancelled, &complete, refresh,
                                             parallel, std::move(callback));
#else
    assert(!progressive);
    auto titles = api.getHydratedCloudLibrary(&recent, &fresh, cancelled, &complete, refresh, parallel);
#endif
    const auto end = Clock::now();
    const bool expect_preview = progressive && !refresh && !partial && scenario != "cancel";
    assert(previews == (expect_preview ? 1 : 0));
    if (scenario == "cached_504" || interrupt) {
        assert(!complete && titles.empty() && recent.empty() && fresh.empty());
    } else if (partial) {
        // Both MRU fallback and a repaired prefix are useful but incomplete.
        assert(!complete && titles.size() == (scenario == "invalid" ? 25u : 1u));
    } else {
        assert(complete && titles.size() == 3000 && recent.size() == 25);
        assert(recent[0].title_id == "LAUNCH-1002975" && recent[0].is_recent);
        assert(recent[0].name == "Title 1002975");
        if (parallel && scenario == "slow_sigl") {
            assert(fresh.empty());
        } else {
            assert(fresh.size() == 35 && fresh[0].name == "Title 1002940");
        }
    }
#ifdef LUNARNX_TEST_CLOUD_WORKERS
    lunar::platform::shutdownNetworkWorkers();
    assert(lunar::platform::activeNetworkWorkerCount() == 0);
#endif
    // API delivery boundary only. A client without previews waits for return.
    // A cached refresh has no new first view. Never count partial results.
    using Ms = std::chrono::duration<double, std::milli>;
    const double first_ms = previews ? Ms(first - start).count()
        : complete && !refresh ? Ms(end - start).count() : -1.0;
    std::cout << first_ms << " " << Ms(end - start).count() << " " << previews;
}
