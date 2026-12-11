// Run tests/xcloud_poster_test.sh from a desktop checkout.
// Exercise the Switch worker and real disk I/O without a network or GPU.
#include <cassert>
#include <atomic>
#include <chrono>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <thread>

namespace {
std::function<void()> worker, pending_ui;
std::function<void()> during_get;
int clients = 0, gets = 0, scans = 0;
bool cancelled = false, partial = false, pause_ui = false;
std::atomic<bool> queued{false};
DIR* countedOpen(const char* path) { ++scans; return opendir(path); }
}

namespace brls {
struct Image {
    int locks = 0, texture = 1, released = 0;
    bool owns = false;
    void ptrLock() { ++locks; }
    void ptrUnlock() { assert(locks > 0); --locks; }
    int getTexture() const { return texture; }
    void setFreeTexture(bool value) { owns = value; }
    void clear() { texture = 0; }
    void setImageFromMem(const unsigned char*, int) {
        if (owns) ++released;
        ++texture;
    }
};
void sync(std::function<void()> fn) {
    if (!pause_ui) return fn();
    pending_ui = std::move(fn);
    queued = true;
}
}

#define opendir(path) countedOpen(path)
#include "poster_loader.cpp"
#undef opendir

namespace lunar::platform {
bool startNetworkWorker(const char*, std::function<void()> fn, size_t) {
    // Deterministic queue boundaries: drain a whole page per worker.
    assert(!worker);
    worker = std::move(fn);
    return true;
}
bool networkWorkersShuttingDown() { return false; }
}
namespace lunar::api {
HttpClient::HttpClient() { ++clients; }
HttpClient::~HttpClient() = default;
HttpResponse HttpClient::get(const std::string&,
                             const std::map<std::string, std::string>&,
                             CancelCallback stop) {
    ++gets;
#ifndef BASELINE
    assert(response_limit_ == 1024 * 1024);
#endif
    if (during_get) {
        std::exchange(during_get, {})();
        cancelled = stop && stop();
    }
    HttpResponse result;
    result.status_code = 200;
    result.network_error = partial || (stop && stop());
    result.body = "\xff\xd8\xff";
    result.body.resize(16 * 1024);
    return result;
}
}

int main(int argc, char**) {
    using namespace lunar::ui;
    namespace fs = std::filesystem;
    auto& loader = PosterLoader::instance();
    auto drain = [] { std::exchange(worker, {})(); };
    const fs::path dir(lunar::get_cover_cache_dir());
    assert(fs::create_directories(dir));
    for (int i = 0; i < 1024; ++i) {
        const auto path = dir / (std::to_string(i) + ".img");
        std::ofstream(path).put('x');
        fs::resize_file(path, 16 * 1024);
    }

    brls::Image cards[12];
    auto page = [&](int n) {
        auto batch = loader.beginBatch();
        for (int i = 0; i < 12; ++i) {
            loader.load(&cards[i], "image-" + std::to_string(12 * n + i), batch);
        }
        drain();
        for (auto& card : cards) assert(card.locks == 0 && card.owns);
    };
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i) page(i);
    auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    std::cout << "cold_ms=" << ms.count() << " clients=" << clients
              << " requests=" << gets << " scans=" << scans << '\n';
    if (argc > 1) return 0;  // benchmark-only mode also runs against the previous implementation
    assert(clients == 10 && scans == 1 && gets == 120);
    for (auto& card : cards) assert(card.released == 9);
    page(0);
    g_memory_cache.clear();
    g_memory_cache_bytes = 0;
    page(0);
    assert(clients == 10 && gets == 120);

    auto batch = loader.beginBatch();
    brls::Image old, skipped, next;
    loader.load(&old, "old", batch);
    loader.load(&skipped, "skipped", batch);
    during_get = [&] {
        batch = loader.beginBatch();
        loader.load(&next, "next", batch);
    };
    drain();
    assert(cancelled && old.texture == 1 && skipped.texture == 1 && next.texture == 2);
    assert(old.locks == 0 && skipped.locks == 0 && next.locks == 0);
    assert(!readDiskPoster("old") && !findCachedPosterLocked("old"));

    partial = true;
    loader.load(&next, "partial", batch);
    drain();
    assert(next.locks == 0 && next.texture == 2 && !readDiskPoster("partial"));
    partial = false;
    // Exercise pruning without physically writing 128 MiB.
    fs::resize_file(dir / "0.img", kPosterDiskCacheLimit);
    #ifndef BASELINE
    g_disk_cache_bytes = kPosterDiskCacheLimit;
    #endif
    loader.load(&next, "trim", batch);
    drain();
    uint64_t bytes = 0;
    for (const auto& e : fs::directory_iterator(dir)) bytes += e.file_size();
    assert(scans == 2 && bytes <= kPosterDiskCacheLimit && readDiskPoster("trim"));

    // No further UI ticks during shutdown. A late sync must be harmless.
    pause_ui = true;
    loader.load(&old, "shutdown", batch);
    std::thread background(drain);
    while (!queued) std::this_thread::yield();
    loader.shutdown();
    background.join();
    pending_ui();
    assert(old.locks == 0 && old.texture == 1);
    std::cout << "poster worker tests passed\n";
}
