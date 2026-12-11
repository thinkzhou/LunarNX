// Invoked by xcloud_latency_test.py with a synthetic account and loopback URLs.
#include "xbox_api_client.h"
#ifdef LUNARNX_TEST_CLOUD_WORKERS
#include "../platform/network_worker.h"
#endif

#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>

int main(int argc, char** argv) {
    using namespace lunar::api;
    using Clock = std::chrono::steady_clock;
    if (argc != 5) return 2;
    const std::string origin = argv[1], scenario = argv[2];
    if (origin.rfind("http://127.0.0.1:", 0) != 0) return 2;
    const bool refresh = scenario == "cached_504";
    const bool interrupt = scenario == "cancel";
    const bool parallel = std::string(argv[3]) == "parallel";
    HttpClient http;
    XboxApiClient api(http, {}, {}, "loopback-test");
    api.setBaseUrl(origin);
    api.setCatalogBaseUrl(origin);
    api.setCatalogLanguage("zh-CN");

    // The server creates this file on receipt of the first GET. No wall-clock
    // threshold or assumptions about relative scheduling of the workers.
    auto cancelled = [&] { return interrupt && std::ifstream(argv[4]).good(); };
    std::vector<CloudTitle> recent, fresh;
    bool complete = false;
    const auto start = Clock::now();
#ifdef XCLOUD_SERIAL_BASELINE
    assert(!parallel);
    auto titles = api.getHydratedCloudLibrary(&recent, &fresh, cancelled, &complete, refresh);
#else
    auto titles = api.getHydratedCloudLibrary(&recent, &fresh, cancelled, &complete, refresh, parallel);
#endif
    const auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start);
    if (refresh || interrupt) {
        assert(!complete && titles.empty() && recent.empty() && fresh.empty());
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
    std::cout << elapsed.count();
}
