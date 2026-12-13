// Run tests/xcloud_poster_test.sh from a desktop checkout.
// Exercise the Switch worker and real disk I/O without a network or GPU.
#include <cassert>
#include <atomic>
#include <chrono>
#include <dirent.h>
#include <deque>
#include <set>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <thread>
#include <utility>
#include <new>
#include "poster_decode.h"

#ifdef BASELINE
// Equivalent to NanoVG's nvgCreateImageMem in the pre-worker-decode version.
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#endif

namespace {
std::deque<std::function<void()>> workers;
std::function<void()> pending_ui;
std::set<int> live;
bool reject_worker = false, throw_sync = false, throw_upload = false;
int badges = 0;
std::function<void()> during_get;
int clients = 0, gets = 0, scans = 0;
int uploads = 0, decodes = 0;
bool ui = false, upload_failed = false, invalid = false;
std::chrono::nanoseconds ui_time{};
std::string fixture(const char* name) {
    std::ifstream f(name, std::ios::binary);
    assert(f.good());
    return {std::istreambuf_iterator<char>(f), {}};
}
std::string bytes, jpeg;
bool cancelled = false, partial = false, pause_ui = false;
std::atomic<bool> queued{false};
DIR* countedOpen(const char* path) {
#ifndef SERIAL_POSTERS
    // The very first SD scan must not sit between decode and UI upload.
    assert(uploads > 0);
#endif
    ++scans;
    return opendir(path);
}
}

int nvgCreateImageRGBA(void*, int width, int height, int, const unsigned char* pixels) {
    assert(ui && width == 240 && height == 360 && pixels);
    if (std::exchange(throw_upload, false)) throw std::bad_alloc();
    if (upload_failed) return 0;
    const int handle = ++uploads + 1;
    assert(live.insert(handle).second);
    return handle;
}
void nvgDeleteImage(void*, int handle) {
    assert(live.erase(handle) == 1);
}

namespace brls {
struct Application { static void* getNVGContext() { return &uploads; } };
struct TextureCache {
    static TextureCache& instance() { static TextureCache cache; return cache; }
    void removeCache(int handle) { assert(handle == 1); ++badges; }
};
struct Image {
    int locks = 0, texture = 1, released = 0;
    bool owns = false;
    void ptrLock() { ++locks; }
    void ptrUnlock() { assert(locks > 0); --locks; }
    int getTexture() const { return texture; }
    bool getFreeTexture() const { return owns; }
    void setFreeTexture(bool value) { owns = value; }
    void clear() { texture = 0; }
    void innerSetImage(int value) {
        assert(value > 0 && live.count(value));
        if (owns) ++released;
        texture = value;
    }
#ifdef BASELINE
    void setImageFromMem(const unsigned char* data, int length) {
        int w, h, n;
        auto* pixels = stbi_load_from_memory(data, length, &w, &h, &n, 4);
        assert(pixels);
        ++decodes;
        innerSetImage(nvgCreateImageRGBA(nullptr, w, h, 0, pixels));
        stbi_image_free(pixels);
    }
#endif
};
void sync(std::function<void()> fn) {
    if (std::exchange(throw_sync, false)) throw std::bad_alloc();
    if (!pause_ui) {
        ui = true;
        const auto start = std::chrono::steady_clock::now();
        fn();
        ui_time += std::chrono::steady_clock::now() - start;
        ui = false;
        return;
    }
    pending_ui = std::move(fn);
    queued = true;
}
}

#ifndef BASELINE
lunar::ui::DecodedPoster measuredDecode(const std::string& data) {
    assert(!ui);
    ++decodes;
    return lunar::ui::decodePoster(data);
}
#define decodePoster(data) measuredDecode(data)
#endif

#define opendir(path) countedOpen(path)
#include "poster_loader.cpp"
#undef opendir
#undef decodePoster

namespace lunar::platform {
bool startNetworkWorker(const char*, std::function<void()> fn, size_t) {
    // Deterministic queue boundaries: drain a whole page per worker.
    if (reject_worker) return false;
    workers.push_back(std::move(fn));
    assert(workers.size() <= 2);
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
    result.body = invalid ? bytes.substr(0, 32) : (gets % 2 ? jpeg : bytes);
    return result;
}
}

int main(int argc, char**) {
    using namespace lunar::ui;
    namespace fs = std::filesystem;
    bytes = fixture("normal");
    assert(bytes.size() <= 16 * 1024);
    bytes.resize(16 * 1024);
    jpeg = fixture("jpeg");
    jpeg.resize(16 * 1024);
    auto decoded_jpeg = decodePoster(jpeg);
    assert(decoded_jpeg.rgba && decoded_jpeg.width == 240 && decoded_jpeg.height == 360);
    assert(std::abs(decoded_jpeg.rgba.get()[0] - 50) < 3 && decoded_jpeg.rgba.get()[3] == 255);
    auto large = decodePoster(fixture("large"));
    assert(large.rgba && large.width == 240 && large.height == 360);
    assert(large.rgba.get()[0] == 2 && large.rgba.get()[3] == 255);
    assert(!decodePoster(fixture("oversize")).rgba);
    assert(!decodePoster(fixture("bomb")).rgba);
    assert(!decodePoster(bytes.substr(0, 32)).rgba);
    auto& loader = PosterLoader::instance();
    auto drain = [] {
        while (!workers.empty()) {
            auto fn = std::move(workers.front());
            workers.pop_front();
            fn();
        }
    };
    const fs::path dir(lunar::get_cover_cache_dir());
    assert(fs::create_directories(dir));
    for (int i = 0; i < 1024; ++i) {
        const auto path = dir / (hashPosterUrl(std::to_string(i)) + ".img");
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
        for (auto& card : cards) {
            assert(card.locks == 0 && live.count(card.texture));
#ifndef SERIAL_POSTERS
            assert(!card.owns && !card.released);
#endif
        }
    };
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i) page(i);
    auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    std::cout << "cold_ms=" << ms.count() << " clients=" << clients
              << " requests=" << gets << " scans=" << scans
              << " ui_callback_us=" << ui_time.count()/1000.0 << '\n';
    assert(uploads == 120 && decodes == 120);
    if (argc > 1) return 0;  // benchmark-only mode also runs against the previous implementation
#ifndef SERIAL_POSTERS
    assert(clients == 10 && scans == 1 && gets == 120);
    assert(badges == 12 && live.size() == 24);
    page(0);
    for (auto& card : cards) loader.release(&card);
    loader.trim();
    assert(live.empty());
    g_memory_cache.clear();
    g_memory_cache_bytes = 0;
    page(0);
    assert(clients == 10 && gets == 120);

    auto batch = loader.beginBatch();
    brls::Image old, skipped, next;
    reject_worker = true;
    loader.load(&old, "rejected", batch);
    assert(!old.locks && workers.empty() && g_running == 0);
    reject_worker = false;
    g_serial_until = {};
    loader.load(&old, "old", batch);
    reject_worker = true;
    loader.load(&skipped, "skipped", batch);
    assert(workers.size() == 1 && g_running == 1);
    reject_worker = false;
    during_get = [&] {
        batch = loader.beginBatch();
        loader.load(&next, "next", batch);
    };
    drain();
    assert(cancelled && old.texture == 1 && skipped.texture == 1 && live.count(next.texture));
    const auto handle = next.texture;
    assert(old.locks == 0 && skipped.locks == 0 && next.locks == 0);
    assert(!readDiskPoster("old") && !findCachedPosterLocked("old"));

    partial = true;
    loader.load(&next, "partial", batch);
    drain();
    assert(next.locks == 0 && next.texture == handle && !readDiskPoster("partial"));
    partial = false;
    // Valid PNG signature but incomplete data. Nothing should reach the UI or cache.
    invalid = true;
    loader.load(&next, "corrupt", batch);
    drain();
    assert(next.locks == 0 && next.texture == handle);
    assert(!readDiskPoster("corrupt") && !findCachedPosterLocked("corrupt"));
    invalid = false;
    upload_failed = true;
    loader.load(&old, "upload-miss", batch);
    drain();
    assert(old.texture == 1 && !old.owns && old.locks == 0);
    upload_failed = false;
    throw_sync = true;
    loader.load(&old, "dispatch-error", batch);
    drain();
    assert(!throw_sync && !old.locks && old.texture == 1 && !g_running);
    throw_upload = true;
    loader.load(&old, "texture-error", batch);
    drain();
    assert(!throw_upload && !old.locks && old.texture == 1 && !g_running);
    // Exercise pruning without physically writing 128 MiB.
    const auto unrelated = dir / "holiday.img";
    std::ofstream(unrelated).put('x');
    fs::last_write_time(unrelated, fs::file_time_type::clock::now() - std::chrono::hours(1));
    fs::resize_file(dir / (hashPosterUrl("0") + ".img"), kPosterDiskCacheLimit);
    #ifndef BASELINE
    g_disk_cache_bytes = kPosterDiskCacheLimit;
    #endif
    loader.load(&next, "trim", batch);
    drain();
    uint64_t bytes = 0;
    for (const auto& e : fs::directory_iterator(dir)) bytes += e.file_size();
    assert(fs::exists(unrelated));
    assert(scans == 2 && bytes <= kPosterDiskCacheLimit && readDiskPoster("trim"));

    // Cancel after decoding, before the queued UI callback gets a turn.
    pause_ui = true;
    const auto uploads_before_cancel = uploads;
    loader.load(&old, "queued", batch);
    std::thread delayed(drain);
    while (!queued) std::this_thread::yield();
    batch = loader.beginBatch();
    assert(old.locks == 0);
    ui = true;
    std::exchange(pending_ui, {})();
    ui = false;
    delayed.join();
    assert(!readDiskPoster("queued"));
    assert(uploads == uploads_before_cancel && old.texture == 1);

    // No further UI ticks during shutdown. A late sync must be harmless.
    queued = false;
    loader.load(&old, "shutdown", batch);
    std::thread background(drain);
    while (!queued) std::this_thread::yield();
    for (auto& card : cards) loader.release(&card);
    loader.release(&next);
    loader.shutdown();
    background.join();
    pending_ui();
    assert(old.locks == 0 && old.texture == 1);
    assert(live.empty());
#endif
    std::cout << "poster worker tests passed\n";
}
