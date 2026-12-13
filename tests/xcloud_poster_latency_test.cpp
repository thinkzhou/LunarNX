// Desktop harness for xcloud_poster_latency_test.py. Use the actual poster
// queue, SD cache, stb decoder, worker manager and libcurl. Only the Borealis
// event loop and texture operations below are stand-ins.
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#define __SWITCH__
#include "poster_decode.h"

namespace {
using Clock = std::chrono::steady_clock;
using Ms = std::chrono::duration<double, std::milli>;
using namespace std::chrono_literals;
const auto ui_thread = std::this_thread::get_id();
std::mutex mutex;
std::condition_variable ready;
std::deque<std::function<void()>> callbacks;
std::atomic<int> decodes{0};
std::atomic<bool> decoding{false};
int uploads = 0;
std::map<int, int> textures; // texture ID -> source image ID stored in the red channel

void pumpUntil(const std::function<bool()>& complete) {
    const auto deadline = Clock::now() + 8s;
    while (!complete()) {
        std::unique_lock<std::mutex> lock(mutex);
        assert(ready.wait_until(lock, deadline, [] { return !callbacks.empty(); }));
        auto task = std::move(callbacks.front());
        callbacks.pop_front();
        lock.unlock();
        task();
    }
}
} // namespace

int nvgCreateImageRGBA(void*, int w, int h, int, const unsigned char* pixels) {
    assert(std::this_thread::get_id() == ui_thread && w == 240 && h == 360 && pixels);
    textures[++uploads] = pixels[0];
    return uploads;
}

void nvgDeleteImage(void*, int texture) {
    assert(std::this_thread::get_id() == ui_thread);
    assert(textures.erase(texture) == 1);
}

namespace brls {
struct TextureCache {
    static TextureCache& instance() { static TextureCache cache; return cache; }
    void removeCache(int) {}
};

struct Application {
    static void* getNVGContext() { return &uploads; }
};

struct Image {
    int locks = 0, texture = 0, expected = 0;
    bool owns = false;
    Clock::time_point applied{};
    void ptrLock() { assert(std::this_thread::get_id() == ui_thread); ++locks; }
    void ptrUnlock() { assert(std::this_thread::get_id() == ui_thread && locks > 0); --locks; }
    int getTexture() const { return texture; }
    bool getFreeTexture() const { return owns; }
    void setFreeTexture(bool value) { owns = value; }
    void clear() {
        if (owns && texture > 0) nvgDeleteImage(nullptr, texture);
        texture = 0;
    }
    void innerSetImage(int id) {
        assert(std::this_thread::get_id() == ui_thread && textures.at(id) == expected);
        clear();
        texture = id;
        applied = Clock::now();
    }
    ~Image() { assert(!locks); clear(); }
};

void sync(std::function<void()> fn) {
    std::lock_guard<std::mutex> lock(mutex);
    callbacks.push_back(std::move(fn));
    ready.notify_one();
}
} // namespace brls

namespace lunar::ui {
DecodedPoster countedDecode(const std::string& bytes) {
    assert(std::this_thread::get_id() != ui_thread);
    assert(!decoding.exchange(true));
    ++decodes;
    auto result = decodePoster(bytes);
    decoding.store(false);
    return result;
}
} // namespace lunar::ui
#define decodePoster countedDecode
#include "poster_loader.cpp"
#undef decodePoster

namespace {
using Loader = lunar::ui::PosterLoader;
using Page = std::array<brls::Image, 12>;

void release(Page& cards) {
#ifdef POSTER_CACHE
    for (auto& card : cards) Loader::instance().release(&card);
#else
    (void)cards;
#endif
}

void enqueue(Page& cards, const std::string& origin, int first, Loader::BatchId batch) {
    for (auto& card : cards) {
        card.expected = first++;
        Loader::instance().load(&card, origin + "/" + std::to_string(card.expected), batch);
    }
}

void waitForPage(const Page& cards) {
    pumpUntil([&] {
        for (const auto& card : cards) if (!card.texture || card.locks) return false;
        return true;
    });
    for (const auto& card : cards) assert(textures.at(card.texture) == card.expected);
}

void page(const std::string& origin, int first, bool revisit = false) {
    Page cards;
    const int before = decodes.load(), uploaded = uploads;
    const auto start = Clock::now();
    enqueue(cards, origin, first, Loader::instance().beginBatch());
    waitForPage(cards);
    std::array<double, 12> elapsed{};
    for (size_t i = 0; i < cards.size(); ++i) {
        elapsed[i] = Ms(cards[i].applied - start).count();
    }
    std::sort(elapsed.begin(), elapsed.end());
    std::cout << elapsed[0] << " " << elapsed[5] << " " << elapsed.back()
              << " " << decodes.load() - before << " " << uploads - uploaded << "\n";
#ifdef POSTER_CACHE
    const int expected = revisit ? 0 : 12;
#else
    (void)revisit;
    const int expected = 12;
#endif
    assert(decodes.load() - before == expected && uploads - uploaded == expected);
    release(cards);
}

#ifdef POSTER_CACHE
void backoff(const std::string& origin) {
    brls::Image denied;
    auto& loader = Loader::instance();
    loader.load(&denied, origin + "/1", loader.beginBatch());
    pumpUntil([&] { return !denied.locks; });
    assert(!denied.texture && !uploads && !decodes);
    page(origin, 2); // HTTP 429 must limit the next page to one transfer at a time.
}

void duplicates(const std::string& origin) {
    // All subscriptions are made before the UI can process any completion.
    // Check pending and active URL coalescing, then unbind each pair.
    Page cards;
    auto& loader = Loader::instance();
    const auto batch = loader.beginBatch();
    for (size_t i = 0; i < cards.size(); ++i) {
        auto& card = cards[i];
        card.expected = 1 + i % 6;
        loader.load(&card, origin + "/" + std::to_string(card.expected), batch);
    }
    waitForPage(cards);
    assert(uploads == 6 && decodes == 6 && textures.size() == 6);
    for (size_t i = 0; i < 6; ++i) {
        assert(cards[i].texture == cards[i + 6].texture);
        loader.release(&cards[i]);
    }
    loader.trim();
    assert(textures.size() == 6);
    release(cards);
    loader.trim();
    assert(textures.empty());
}

void pinned(const std::string& origin) {
    // Simulate delayed destruction after navigation and two views sharing each
    // handle. A full pool must evict only unbound images.
    Page old, duplicate;
    auto& loader = Loader::instance();
    enqueue(old, origin, 1, loader.beginBatch());
    waitForPage(old);
    enqueue(duplicate, origin, 1, loader.beginBatch());
    waitForPage(duplicate);
    assert(uploads == 12 && decodes == 12);
    release(old);
    page(origin, 13);
    page(origin, 25);
    assert(textures.size() == 24);
    loader.trim();
    assert(textures.size() == 12);
    for (const auto& card : duplicate) assert(textures.at(card.texture) == card.expected);
    release(duplicate);
    loader.trim();
    assert(textures.empty());
}
#endif

void cancel(const std::string& origin) {
    // The loopback server holds the response until the UI switches batch.
    Page old;
    auto& loader = Loader::instance();
    enqueue(old, origin, 1, loader.beginBatch());
    const auto deadline = Clock::now() + 5s;
    while (!std::filesystem::exists("waiting")) {
        assert(Clock::now() < deadline);
        std::this_thread::sleep_for(1ms);
    }
    loader.beginBatch();
    for (const auto& card : old) assert(!card.locks);
    release(old);
    std::ofstream("resumed") << "ok";
    page(origin, 13);
    for (const auto& card : old) assert(!card.texture && !card.locks);
    assert(uploads == 12);
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 3);
    const std::string origin = argv[1], scenario = argv[2];
    assert(origin.rfind("http://127.0.0.1:", 0) == 0);
    std::filesystem::create_directories(lunar::get_cover_cache_dir());
    if (scenario == "cancel") {
        cancel(origin);
#ifdef POSTER_CACHE
    } else if (scenario == "backoff") {
        backoff(origin);
    } else if (scenario == "duplicates") {
        duplicates(origin);
    } else if (scenario == "pinned") {
        pinned(origin);
#endif
    } else {
        page(origin, 1);
        if (scenario == "delay80" || scenario == "local") {
            page(origin, 13);
            page(origin, 1, true);
        } else if (scenario == "evict") {
            for (int i = 1; i < 8; ++i) {
                page(origin, i * 12 + 1);
                assert(textures.size() <= 24);
            }
            page(origin, 1); // compressed bytes hit, old GPU entry evicted
        }
    }
    Loader::instance().shutdown();
    lunar::platform::shutdownNetworkWorkers();
    assert(lunar::platform::activeNetworkWorkerCount() == 0 && textures.empty());
    pumpUntil([] { return callbacks.empty(); });
}
