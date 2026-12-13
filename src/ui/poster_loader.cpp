#include "poster_loader.h"
#include "poster_decode.h"
#include "poster_texture_cache.h"

#include "../api/http_client.h"
#include "../common.h"
#include "../diagnostics.h"
#include "../platform/network_worker.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef __SWITCH__
#include <dirent.h>
#include <sys/stat.h>
#endif

#ifdef __SWITCH__
#include <borealis/core/thread.hpp>
#endif

namespace lunar::ui {
namespace {

struct PosterJob {
    std::vector<brls::Image*> views;
    std::string url;
    PosterLoader::BatchId batch = 0;
};

using Job = std::shared_ptr<PosterJob>;
using Clock = std::chrono::steady_clock;
constexpr size_t kWorkers = 2;
std::mutex g_mutex, g_prepare, g_disk_writer;
std::condition_variable g_worker_idle;
std::deque<Job> g_queue;
std::array<Job, kWorkers> g_active;
size_t g_running = 0;
Clock::time_point g_serial_until{};
PosterTextureCache g_textures;
std::atomic<bool> g_shutting_down{false};
PosterLoader::BatchId g_batch = 0;

constexpr size_t kPosterMemoryCacheLimit = 8 * 1024 * 1024;
constexpr size_t kMaximumPosterBytes = 1024 * 1024;
constexpr size_t kPosterDiskCacheLimit = 128 * 1024 * 1024;
constexpr size_t kPosterDiskCacheTrimTarget = 96 * 1024 * 1024;

struct CachedPoster {
    std::shared_ptr<const std::string> bytes;
    uint64_t last_used = 0;
};

std::unordered_map<std::string, CachedPoster> g_memory_cache;
size_t g_memory_cache_bytes = 0;
uint64_t g_cache_access = 0;
// Only the serialized SD writer adds covers. Account bytes conservatively between
// scans (overwrites or corrupt-file removal can only lower the real total).
std::optional<uint64_t> g_disk_cache_bytes;
bool isBatchCurrent(PosterLoader::BatchId batch);

std::string hashPosterUrl(const std::string& url) {
    uint64_t hash = 1469598103934665603ULL;
    for (unsigned char ch : url) {
        hash ^= ch;
        hash *= 1099511628211ULL;
    }
    std::ostringstream stream;
    stream << std::hex << std::setw(16) << std::setfill('0') << hash;
    return stream.str();
}

std::string cachedPosterPath(const std::string& url) {
    return std::string(lunar::get_cover_cache_dir()) + "/" +
           hashPosterUrl(url) + ".img";
}

bool hasImageSignature(const std::string& bytes) {
    if (bytes.size() >= 3 &&
        static_cast<unsigned char>(bytes[0]) == 0xff &&
        static_cast<unsigned char>(bytes[1]) == 0xd8 &&
        static_cast<unsigned char>(bytes[2]) == 0xff) return true;
    static constexpr unsigned char png[] =
        {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
    if (bytes.size() >= sizeof(png) &&
        std::equal(std::begin(png), std::end(png),
                   reinterpret_cast<const unsigned char*>(bytes.data()))) return true;
    return false;
}

void ensurePosterCacheDirectory() {
#ifdef __SWITCH__
    ::mkdir("sdmc:/switch", 0777);
    ::mkdir("sdmc:/switch/LunarNX", 0777);
    ::mkdir("sdmc:/switch/LunarNX/cache", 0777);
    ::mkdir(lunar::get_cover_cache_dir(), 0777);
#endif
}

std::shared_ptr<const std::string> readDiskPoster(const std::string& url) {
    std::ifstream input(cachedPosterPath(url), std::ios::binary | std::ios::ate);
    if (!input) return {};
    const auto size = input.tellg();
    if (size <= 0 || static_cast<size_t>(size) > kMaximumPosterBytes) return {};
    input.seekg(0);
    std::string bytes(static_cast<size_t>(size), '\0');
    input.read(bytes.data(), size);
    if (!input.good() || !hasImageSignature(bytes)) {
        input.close();
        std::remove(cachedPosterPath(url).c_str());
        return {};
    }
    return std::make_shared<const std::string>(std::move(bytes));
}

bool reserveDiskPosterSpace(size_t incoming, PosterLoader::BatchId batch) {
    if (g_disk_cache_bytes && *g_disk_cache_bytes + incoming <= kPosterDiskCacheLimit)
        return true;
    ensurePosterCacheDirectory();
    DIR* directory = opendir(lunar::get_cover_cache_dir());
    if (!directory) return false;
    struct Entry { std::string path; uint64_t size; time_t modified; };
    std::vector<Entry> entries;
    uint64_t total = 0;
    bool complete = true;
    while (auto* item = readdir(directory)) {
        // Only prune cache entries written by this loader. Leave any
        // unrelated files and temporary writes alone.
        std::string_view filename(item->d_name);
        if (filename.size() != 20 || filename.substr(16) != ".img" ||
            filename.substr(0, 16).find_first_not_of("0123456789abcdef") !=
                std::string_view::npos) continue;
        if (!isBatchCurrent(batch)) {
            complete = false;
            break;
        }
        const std::string path = std::string(lunar::get_cover_cache_dir()) + "/" + item->d_name;
        struct stat info {};
        if (::stat(path.c_str(), &info) != 0) {
            complete = false;
            break;
        }
        if (!S_ISREG(info.st_mode)) continue;
        const auto size = static_cast<uint64_t>(info.st_size);
        entries.push_back({path, size, info.st_mtime});
        total += size;
    }
    closedir(directory);
    if (!complete) return false;
    if (total + incoming > kPosterDiskCacheLimit) {
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            return a.modified < b.modified;
        });
        for (const auto& entry : entries) {
            if (total <= kPosterDiskCacheTrimTarget) break;
            if (!isBatchCurrent(batch)) return false;
            if (std::remove(entry.path.c_str()) == 0) total -= entry.size;
        }
    }
    g_disk_cache_bytes = total;
    return total + incoming <= kPosterDiskCacheLimit;
}

void writeDiskPoster(const std::string& url, const std::string& bytes,
                     PosterLoader::BatchId batch) {
    if (!reserveDiskPosterSpace(bytes.size(), batch) || !isBatchCurrent(batch)) return;
    const std::string path = cachedPosterPath(url);
    const std::string temporary = path + ".tmp";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) {
        g_disk_cache_bytes.reset();
        return;
    }
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (!output.good() || !isBatchCurrent(batch)) {
        std::remove(temporary.c_str());
        return;
    }
    std::remove(path.c_str());
    if (std::rename(temporary.c_str(), path.c_str()) != 0) {
        std::remove(temporary.c_str());
    } else {
        *g_disk_cache_bytes += bytes.size();
    }
}

std::shared_ptr<const std::string> findCachedPosterLocked(const std::string& url) {
    auto it = g_memory_cache.find(url);
    if (it == g_memory_cache.end()) return {};
    it->second.last_used = ++g_cache_access;
    return it->second.bytes;
}

void cachePosterLocked(const std::string& url,
                       const std::shared_ptr<const std::string>& bytes) {
    if (!bytes || bytes->empty() || bytes->size() > kMaximumPosterBytes) return;
    auto existing = g_memory_cache.find(url);
    if (existing != g_memory_cache.end()) {
        g_memory_cache_bytes -= existing->second.bytes->size();
    }
    g_memory_cache[url] = CachedPoster{bytes, ++g_cache_access};
    g_memory_cache_bytes += bytes->size();

    while (g_memory_cache_bytes > kPosterMemoryCacheLimit &&
           g_memory_cache.size() > 1) {
        auto oldest = std::min_element(
            g_memory_cache.begin(), g_memory_cache.end(),
            [](const auto& left, const auto& right) {
                return left.second.last_used < right.second.last_used;
            });
        if (oldest == g_memory_cache.end()) break;
        g_memory_cache_bytes -= oldest->second.bytes->size();
        g_memory_cache.erase(oldest);
    }
}

std::string posterThumbnailUrl(const std::string& url) {
    if (url.find("store-images.s-microsoft.com") == std::string::npos) {
        return url;
    }
    const char separator = url.find('?') == std::string::npos ? '?' : '&';
    return url + separator + "w=240&h=360&q=80&format=jpg";
}

bool isBatchCurrent(PosterLoader::BatchId batch) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return batch != 0 && batch == g_batch;
}

void unlockViews(std::vector<brls::Image*>& views) {
    for (auto* view : views) view->ptrUnlock();
    views.clear();
}

// Only the UI thread removes views from a job. Workers access the list only
// under g_mutex, never dereference it, and keep no other raw view references.
void unsubscribe(brls::Image* view) {
    size_t unlock = 0;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        auto remove = [&](const Job& job) {
            if (!job) return;
            auto it = std::find(job->views.begin(), job->views.end(), view);
            if (it != job->views.end()) {
                job->views.erase(it);
                ++unlock;
            }
        };
        for (const auto& job : g_active) remove(job);
        for (auto it = g_queue.begin(); it != g_queue.end();) {
            remove(*it);
            if ((*it)->views.empty()) it = g_queue.erase(it);
            else ++it;
        }
    }
    for (size_t i = 0; i < unlock; ++i) view->ptrUnlock();
}

void deliver(const Job& job, const DecodedPoster& poster) {
    std::vector<brls::Image*> views;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        views.swap(job->views);
    }
    if (views.empty()) return;
    try {
        if (poster.rgba && isBatchCurrent(job->batch)) {
            const auto start = std::chrono::steady_clock::now();
            const int texture = g_textures.acquire(job->url, &poster);
            if (texture) for (auto* view : views) g_textures.bind(view, texture);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            lunar::diagnosticLog("xcloud-perf", "poster_apply_us=%lld width=%d height=%d views=%zu ok=%d",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()),
                poster.width, poster.height, views.size(), texture != 0);
        }
    } catch (...) {
        // A failed GPU allocation must not strand the view locks or leave
        // the worker waiting for a callback that has already run.
        lunar::diagnosticLog("poster", "failed to apply poster");
    }
    unlockViews(views);
}

struct UiCompletion {
    std::mutex mutex;
    std::condition_variable condition;
    bool done = false;
};

bool runOnUiAndWait(std::function<void()> action) {
    auto completion = std::make_shared<UiCompletion>();
    brls::sync([action = std::move(action), completion]() {
        if (!g_shutting_down.load()) action();
        {
            std::lock_guard<std::mutex> lock(completion->mutex);
            completion->done = true;
        }
        completion->condition.notify_one();
    });
    std::unique_lock<std::mutex> lock(completion->mutex);
    while (!completion->done && !g_shutting_down.load()) {
        completion->condition.wait_for(lock, std::chrono::milliseconds(10));
    }
    return completion->done && !g_shutting_down.load();
}

using PosterHttp = std::optional<lunar::api::HttpClient>;

DecodedPoster preparePoster(const Job& job, PosterHttp& client,
                            std::shared_ptr<const std::string>& pending_write) {
    const auto cancelled = [&] {
        if (g_shutting_down.load() || lunar::platform::networkWorkersShuttingDown()) return true;
        std::lock_guard<std::mutex> lock(g_mutex);
        return job->batch != g_batch || job->views.empty();
    };
    const auto& url = job->url;
    const auto decode = [&](const std::shared_ptr<const std::string>& body) -> DecodedPoster {
        if (!body || cancelled()) return {};
        const auto start = Clock::now();
        auto poster = decodePoster(*body);
        lunar::diagnosticLog("xcloud-perf", "poster_decode_us=%lld bytes=%zu ok=%d",
            static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                Clock::now() - start).count()), body->size(), poster.rgba ? 1 : 0);
        return poster;
    };
    {
        // One decoder and one compressed cache. Never hold this mutex
        // during HTTP, a UI wait, directory traversal or a disk write.
        std::lock_guard<std::mutex> prepare(g_prepare);
        if (cancelled()) return {};
        if (auto body = findCachedPosterLocked(url)) return decode(body);
        if (auto body = readDiskPoster(url)) {
            auto poster = decode(body);
            if (cancelled()) return {};
            if (poster.rgba) {
                cachePosterLocked(url, body);
                return poster;
            }
            std::remove(cachedPosterPath(url).c_str());
        }
    }
    if (cancelled()) return {};
    if (!client) {
        client.emplace();
        client->requireXboxTls();
        client->setTransferTimeoutMs(6000);
        client->setResponseLimitBytes(kMaximumPosterBytes);
    }
    const auto start = Clock::now();
    auto resp = client->get(url, {{"Accept", "image/jpeg, image/png"}}, cancelled);
    if (cancelled()) return {};
    const auto elapsed = Clock::now() - start;
    const bool backoff = resp.network_error || resp.status_code == 429 || resp.status_code >= 500;
    if (backoff) {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_serial_until = Clock::now() + std::chrono::seconds(30);
    }
    lunar::diagnosticLog("xcloud-perf", "poster_get_ms=%lld bytes=%zu status=%d backoff=%d",
        static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()),
        resp.body.size(), resp.status_code, backoff);
    if (resp.network_error || resp.status_code != 200 ||
        resp.body.size() > kMaximumPosterBytes || !hasImageSignature(resp.body)) return {};

    auto body = std::make_shared<const std::string>(std::move(resp.body));
    std::lock_guard<std::mutex> prepare(g_prepare);
    auto poster = decode(body);
    if (poster.rgba && !cancelled()) {
        cachePosterLocked(url, body);
        pending_write = std::move(body);
    }
    return poster;
}

void runQueueWorker() {
    PosterHttp client;
    Job job;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (job) {
                for (auto& slot : g_active) if (slot == job) slot.reset();
            }
            if (g_shutting_down.load() || g_queue.empty() ||
                (g_running > 1 && Clock::now() < g_serial_until)) {
                --g_running;
                g_worker_idle.notify_all();
                return;
            }
            job = std::move(g_queue.front());
            g_queue.pop_front();
            for (auto& slot : g_active) {
                if (!slot) { slot = job; break; }
            }
        }
        std::shared_ptr<DecodedPoster> ready;
        std::shared_ptr<const std::string> pending_write;
        try {
            ready = std::make_shared<DecodedPoster>(preparePoster(job, client, pending_write));
        } catch (...) {
            lunar::diagnosticLog("poster", "failed to prepare poster");
        }
        // Stale bindings were already removed by beginBatch on the UI thread.
        bool completed = false;
        while (!g_shutting_down.load() && isBatchCurrent(job->batch)) {
            try {
                completed = runOnUiAndWait([ready, job] {
                    if (ready) deliver(job, *ready);
                    else deliver(job, DecodedPoster{});
                });
                break;
            } catch (...) {
                // Even queuing the UI callback can fail under memory pressure.
                // Drop the allocation and retry just the unlock on the UI.
                // A page change or shutdown releases the views instead.
                ready.reset();
                pending_write.reset();
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        ready.reset();
        // Let the UI and the next decode proceed before the first SD scan.
        // Keep at most one pending body per worker. A new page can interrupt
        // both the walk and the commit without losing the in-memory copy.
        if (!completed || !pending_write) continue;
        try {
            std::lock_guard<std::mutex> writer(g_disk_writer);
            if (isBatchCurrent(job->batch))
                writeDiskPoster(job->url, *pending_write, job->batch);
        } catch (...) {
            lunar::diagnosticLog("poster", "skipped SD cache write");
        }
    }
}

void startQueueWorker() {
    bool started = false;
    try {
        started = lunar::platform::startNetworkWorker("poster-load", runQueueWorker, 1024 * 1024);
    } catch (...) {
        lunar::diagnosticLog("poster", "worker allocation failed");
    }
    if (started) return;
    std::deque<Job> failed;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_serial_until = Clock::now() + std::chrono::seconds(30);
        if (--g_running == 0) failed.swap(g_queue);
        g_worker_idle.notify_all();
    }
    for (auto& job : failed) unlockViews(job->views);
    lunar::diagnosticLog("poster", "queue worker start failed jobs=%zu", failed.size());
}

} // namespace

PosterLoader& PosterLoader::instance() {
    static PosterLoader loader;
    return loader;
}

#ifdef __SWITCH__

PosterLoader::BatchId PosterLoader::beginBatch() {
    std::deque<Job> cancelled;
    std::array<std::vector<brls::Image*>, kWorkers> active;
    BatchId batch;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_shutting_down.load()) return 0;
        batch = ++g_batch;
        if (batch == 0) batch = ++g_batch;
        for (size_t i = 0; i < kWorkers; ++i) {
            if (g_active[i]) active[i].swap(g_active[i]->views);
        }
        cancelled.swap(g_queue);
    }
    for (auto& views : active) unlockViews(views);
    for (auto& job : cancelled) unlockViews(job->views);
    lunar::diagnosticLog("poster", "begin batch=%u cancelled=%zu", batch, cancelled.size());
    return batch;
}

void PosterLoader::load(brls::Image* view, const std::string& url, BatchId batch) {
    if (!view || url.empty() || g_shutting_down.load() || !isBatchCurrent(batch)) return;
    const auto key = posterThumbnailUrl(url);
    unsubscribe(view);
    if (const int texture = g_textures.acquire(key)) {
        g_textures.bind(view, texture);
        lunar::diagnosticLog("xcloud-perf", "poster_texture_hit=1 batch=%u", batch);
        return;
    }

    bool start_worker = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_shutting_down.load() || batch != g_batch) return;
        // Multiple editions can share the same artwork. Keep one HTTP request,
        // decode and GPU upload, while retaining each waiting view separately.
        auto subscribe = [&](const Job& job) {
            if (!job || job->batch != batch || job->views.empty() || job->url != key) return false;
            job->views.push_back(view);
            view->ptrLock();
            return true;
        };
        for (const auto& job : g_active) if (subscribe(job)) return;
        for (const auto& job : g_queue) if (subscribe(job)) return;
        auto job = std::make_shared<PosterJob>();
        job->batch = batch;
        job->url = key;
        job->views.push_back(view);
        g_queue.push_back(std::move(job));
        view->ptrLock();
        if (!g_running || (g_running < kWorkers && Clock::now() >= g_serial_until)) {
            ++g_running;
            start_worker = true;
        }
    }
    if (start_worker) startQueueWorker();
}

void PosterLoader::release(brls::Image* view) {
    if (!view) return;
    unsubscribe(view);
    g_textures.release(view);
}

void PosterLoader::clear(brls::Image* view) {
    if (!view) return;
    release(view);
    if (view->getTexture() > 0 && !view->getFreeTexture())
        brls::TextureCache::instance().removeCache(view->getTexture());
    view->clear();
}

void PosterLoader::trim() {
    g_textures.trim();
}

#endif

void PosterLoader::shutdown() {
    // Exit runs on the UI thread. First return all pointer locks, then stop
    // workers. No late sync callback is required for this wait to complete.
    beginBatch();
    std::unique_lock<std::mutex> lock(g_mutex);
    g_shutting_down = true;
    g_worker_idle.wait(lock, [] { return !g_running; });
    lock.unlock();
    g_memory_cache.clear();
    g_memory_cache_bytes = 0;
    g_textures.trim();
}

} // namespace lunar::ui
