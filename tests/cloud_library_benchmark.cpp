// Host-only CPU microbenchmark. No network, controller snapshots, views or textures.
// g++ -std=c++17 -O2 tests/cloud_library_benchmark.cpp src/ui/cloud_library_model.cpp -o /tmp/cloud-bench
#include "../src/ui/cloud_library_model.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>

using lunar::api::CloudTitle;
using namespace lunar::ui;

namespace {

using Clock = std::chrono::steady_clock;

template <typename Work>
void measure(size_t titles, const char* scenario, size_t batch, Work work) {
    std::vector<double> samples;
    size_t checksum = 0;
    for (int sample = -5; sample < 101; ++sample) {
        const auto start = Clock::now();
        for (size_t i = 0; i < batch; ++i) checksum += work(i);
        const auto elapsed = Clock::now() - start;
        if (sample >= 0) {
            samples.push_back(std::chrono::duration<double, std::nano>(elapsed).count() / batch);
        }
    }
    std::sort(samples.begin(), samples.end());
    std::printf("%zu,%s,%.2f,%.2f,%zu\n", titles, scenario, samples[50], samples[95], checksum);
}

void run(size_t n) {
    std::vector<CloudTitle> library;
    // Same permutation across standard library implementations, 10% query hits.
    for (size_t i = 0; i < n; ++i) {
        const size_t id = i * 7919 % n;
        const std::string code = std::to_string(100000 + id);
        const std::string prefix = id % 10 == 0 ? "Orbit Racers " :
            (id % 3 == 0 ? "星际旅行 " : "Racing Adventure ");
        library.push_back({"GAME_" + code, "9ABCDE" + code, prefix + code,
                           "https://example.invalid/poster/" + code,
                           "Studio " + std::to_string(id % 37)});
    }
    const std::vector<CloudTitle> recent(library.begin(), library.begin() + 20);
    const std::vector<CloudTitle> added(library.end() - 36, library.end());
    auto tab = [&](const char* scenario, size_t expected, CloudLibraryFilter filter,
                   CloudLibrarySort sort, const std::string& query = "") {
        measure(n, scenario, 1, [&](size_t) {
            const auto view = buildCloudLibraryViewModel(library, recent, added, query, filter, sort);
            if (view.total_matches != expected || view.items.size() != expected) std::abort();
            return view.total_matches + view.items.front().name.size();
        });
    };
    tab("recent", 20, CloudLibraryFilter::Recent, CloudLibrarySort::RecentFirst);
    tab("new", 36, CloudLibraryFilter::New, CloudLibrarySort::RecentFirst);
    tab("all", n, CloudLibraryFilter::All, CloudLibrarySort::RecentFirst);
    tab("publisher", n, CloudLibraryFilter::All, CloudLibrarySort::Publisher);
    tab("search_10pct", n / 10, CloudLibraryFilter::Recent, CloudLibrarySort::RecentFirst, "ORBIT");
    // Window arithmetic only. Batch calls to amortize reading the clock.
    const auto count = cloudPageFor(n, 0).count;
    measure(n, "page_window", 4096, [&](size_t i) {
        const auto page = cloudPageFor(n, i % count);
        return page.begin + page.focusSlot(11);
    });
}

} // namespace

int main() {
    std::puts("titles,scenario,p50_ns,p95_ns,checksum");
    run(1000);
    run(3000);
}
