#include "poster_loader.h"
#include "poster_decode.h"

#include "../api/http_client.h"
#include "../common.h"
#include "../diagnostics.h"
#include "../platform/network_worker.h"

#include <algorithm>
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
    brls::Image* image = nullptr;
    std::string url;
    uint32_t seq = 0;
    PosterLoader::BatchId batch = 0;
};

std::mutex g_mutex;
std::condition_variable g_worker_idle;
std::deque<PosterJob> g_queue;
bool g_running = false;
// The UI owns this lock, even while the worker fetches the bytes. Batches
// or shutdown can release it without waiting for another brls::sync tick.
brls::Image* g_active_image = nullptr;
std::atomic<bool> g_shutting_down{false};
std::atomic<uint32_t> g_seq{0};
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
// Only the serial worker writes covers. Account bytes conservatively between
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
        if (item->d_name[0] == '.') continue;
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

void replacePosterTexture(brls::Image* image, const DecodedPoster& poster) {
    // Only the UI thread touches NanoVG. Keep the existing ownership flag
    // until innerSetImage has released the old texture (if owned).
    const auto start = std::chrono::steady_clock::now();
    auto* context = brls::Application::getNVGContext();
    if (!context) return;
    const int texture = nvgCreateImageRGBA(context, poster.width, poster.height, 0, poster.rgba.get());
    if (texture <= 0) return;
    image->innerSetImage(texture);
    image->setFreeTexture(true);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    lunar::diagnosticLog("xcloud-perf", "poster_apply_us=%lld width=%d height=%d",
        static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()),
        poster.width, poster.height);
}

void unlockJob(PosterJob& job) {
    if (!job.image) return;
    job.image->ptrUnlock();
    job.image = nullptr;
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

void markWorkerIdle() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_running = false;
    g_worker_idle.notify_all();
}

void runQueueWorker() {
    // A warm page creates no HTTP client. Misses on the same worker can
    // reuse curl's connection and DNS caches without sharing across threads.
    std::optional<lunar::api::HttpClient> client;
    while (true) {
        PosterJob job;
        std::shared_ptr<const std::string> body;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_shutting_down.load() || g_queue.empty()) {
                g_running = false;
                g_worker_idle.notify_all();
                return;
            }
            job = std::move(g_queue.front());
            g_queue.pop_front();
            g_active_image = job.image;
        }
        const auto batch = job.batch;
        const auto cancelled = [batch]() {
            return g_shutting_down.load() || !isBatchCurrent(batch) ||
                   lunar::platform::networkWorkersShuttingDown();
        };
        const auto url = posterThumbnailUrl(job.url);
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            body = findCachedPosterLocked(url);
        }
        const bool memory_hit = static_cast<bool>(body);
        if (!body && !cancelled()) body = readDiskPoster(url);
        auto decode = [&]() -> DecodedPoster {
            if (!body || cancelled()) return {};
            const auto start = std::chrono::steady_clock::now();
            auto poster = decodePoster(*body);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            lunar::diagnosticLog("xcloud-perf", "poster_decode_us=%lld bytes=%zu ok=%d",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()),
                body->size(), poster.rgba ? 1 : 0);
            return poster;
        };

        auto poster = decode();
        if (!poster.rgba && !memory_hit && !cancelled()) {
            // A cache file written by an older build may have only a
            // plausible signature. Retry it once and never save invalid data.
            if (body) std::remove(cachedPosterPath(url).c_str());
            if (!client) client.emplace().setResponseLimitBytes(kMaximumPosterBytes);
            auto& http = *client;
            auto resp = http.get(url, {{"Accept", "image/jpeg, image/png"}}, cancelled);
            if (!cancelled() && !resp.network_error && resp.status_code == 200 &&
                resp.body.size() <= kMaximumPosterBytes && hasImageSignature(resp.body)) {
                body = std::make_shared<const std::string>(std::move(resp.body));
                poster = decode();
                if (poster.rgba && !cancelled()) writeDiskPoster(url, *body, batch);
            }
        }
        if (poster.rgba && !memory_hit && !cancelled()) {
            std::lock_guard<std::mutex> lock(g_mutex);
            cachePosterLocked(url, body);
        }

        // beginBatch/shutdown already returned the active image lock on the UI.
        if (!isBatchCurrent(batch)) continue;
        auto ready = std::make_shared<DecodedPoster>(std::move(poster));
        if (!runOnUiAndWait([ready, batch]() {
            brls::Image* image;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                image = std::exchange(g_active_image, nullptr);
            }
            if (!image) return;
            if (ready->rgba && isBatchCurrent(batch)) replacePosterTexture(image, *ready);
            image->ptrUnlock();
        })) {
            markWorkerIdle();
            return;
        }
    }
}

void startQueueWorker() {
    const bool started = lunar::platform::startNetworkWorker(
        "poster-load",
        []() { runQueueWorker(); },
        1 * 1024 * 1024);
    if (!started) {
        std::deque<PosterJob> failed;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_running = false;
            g_worker_idle.notify_all();
            failed.swap(g_queue);
        }
        for (auto& job : failed) {
            if (job.image) {
                job.image->ptrUnlock();
                job.image = nullptr;
            }
        }
        lunar::diagnosticLog("poster", "queue worker start failed jobs=%zu",
                             failed.size());
    }
}

} // namespace

PosterLoader& PosterLoader::instance() {
    static PosterLoader loader;
    return loader;
}

#ifdef __SWITCH__

PosterLoader::BatchId PosterLoader::beginBatch() {
    std::deque<PosterJob> cancelled;
    BatchId batch = 0;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_shutting_down.load()) return 0;
        batch = ++g_batch;
        if (batch == 0) batch = ++g_batch;
        if (g_active_image) std::exchange(g_active_image, nullptr)->ptrUnlock();
        cancelled.swap(g_queue);
    }

    for (auto& job : cancelled) {
        lunar::diagnosticLog("poster", "cancel queued seq=%u batch=%u",
                             job.seq, job.batch);
        job.image->ptrUnlock();
        job.image = nullptr;
    }
    lunar::diagnosticLog("poster", "begin batch=%u cancelled=%zu",
                         batch, cancelled.size());
    return batch;
}

void PosterLoader::load(brls::Image* view, const std::string& url, BatchId batch) {
    if (!view || url.empty()) return;
    const uint32_t seq = ++g_seq;
    bool start_worker = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_shutting_down.load() || batch == 0 || batch != g_batch) {
            lunar::diagnosticLog("poster", "ignore stale enqueue seq=%u batch=%u current=%u",
                                 seq, batch, g_batch);
            return;
        }

        view->ptrLock();
        g_queue.push_back(PosterJob{view, url, seq, batch});
        if (!g_running) {
            g_running = true;
            start_worker = true;
        }
    }
    if (start_worker) startQueueWorker();
}

void PosterLoader::clear(brls::Image* view) {
    if (!view) return;
    // Remove pending jobs for this image.
    std::deque<PosterJob> removed;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_active_image == view) std::exchange(g_active_image, nullptr)->ptrUnlock();
        std::deque<PosterJob> kept;
        while (!g_queue.empty()) {
            auto job = std::move(g_queue.front());
            g_queue.pop_front();
            if (job.image == view) removed.push_back(std::move(job));
            else kept.push_back(std::move(job));
        }
        g_queue.swap(kept);
    }
    for (auto& job : removed) unlockJob(job);
    view->clear();
}

#endif

void PosterLoader::shutdown() {
    std::deque<PosterJob> cancelled;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_shutting_down = true;
        ++g_batch;
        if (g_active_image) std::exchange(g_active_image, nullptr)->ptrUnlock();
        cancelled.swap(g_queue);
    }
    // Wake a worker blocked waiting for its UI completion. During Borealis'
    // exit event no more sync callbacks are executed, so waiting here would
    // otherwise deadlock the UI thread immediately before view destruction.
    g_worker_idle.notify_all();
    for (auto& job : cancelled) unlockJob(job);

    std::unique_lock<std::mutex> lock(g_mutex);
    g_worker_idle.wait(lock, []() { return !g_running; });
    g_memory_cache.clear();
    g_memory_cache_bytes = 0;
}

} // namespace lunar::ui
