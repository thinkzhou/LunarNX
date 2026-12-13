#include "poster_decode.h"

#include <algorithm>

namespace {

// The loader serializes this decoder. Bound *all* scratch allocations per call,
// including a PNG's potentially much larger decompressed stream. Charge each
// allocation in full, even when it replaces an earlier allocation.
constexpr size_t kAllocationBudget = 12 * 1024 * 1024;
constexpr int kMaxPixels = 1024 * 1024;
size_t remaining = 0;

void* posterAllocate(void* ptr, size_t size) {
    if (!size || size > remaining) return nullptr;
    remaining -= size;
    return std::realloc(ptr, size);
}

} // namespace

// Switch builds disable stb thread-local storage. Keep this decoder private
// to the worker so its error/settings globals never race NanoVG's decoder.
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#ifndef STBI_NO_THREAD_LOCALS
#define STBI_NO_THREAD_LOCALS
#endif
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_MAX_DIMENSIONS 2048
#define STBI_MALLOC(n) posterAllocate(nullptr, n)
#define STBI_REALLOC(p, n) posterAllocate(p, n)
#define STBI_FREE(p) std::free(p)
#if defined(__ARM_NEON)
#define STBI_NEON
#endif
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include <stb_image.h>
#pragma GCC diagnostic pop

namespace lunar::ui {

DecodedPoster decodePoster(const std::string& bytes) {
    if (bytes.empty() || bytes.size() > 1024 * 1024) return {};
    remaining = kAllocationBudget;
    const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
    const int length = static_cast<int>(bytes.size());
    int w = 0, h = 0, channels = 0;
    if (!stbi_info_from_memory(data, length, &w, &h, &channels) ||
        w <= 0 || h <= 0 || w > kMaxPixels / h) return {};

    DecodedPoster result;
    result.rgba.reset(stbi_load_from_memory(data, length, &w, &h, &channels, 4));
    if (!result.rgba || w <= 0 || h <= 0 || w > kMaxPixels / h) return {};
    result.width = w;
    result.height = h;
    // Normal Microsoft thumbnails already fit. Box-filter oversized covers
    // before handing them to the UI, preserving aspect ratio and upload size.
    if (w <= 240 && h <= 360) return result;
    if (w * 360 >= h * 240) {
        result.width = 240;
        result.height = std::max(1, h * 240 / w);
    } else {
        result.width = std::max(1, w * 360 / h);
        result.height = 360;
    }

    auto* dst = static_cast<unsigned char*>(posterAllocate(nullptr, result.width * result.height * 4));
    if (!dst) return {};
    for (int y = 0; y < result.height; ++y) {
        const int y0 = y * h / result.height, y1 = (y + 1) * h / result.height;
        for (int x = 0; x < result.width; ++x) {
            const int x0 = x * w / result.width, x1 = (x + 1) * w / result.width;
            unsigned sum[4] = {};
            for (int sy = y0; sy < y1; ++sy) {
                const auto* src = result.rgba.get() + (sy * w + x0) * 4;
                for (int sx = x0; sx < x1; ++sx) {
                    for (int c = 0; c < 4; ++c) sum[c] += *src++;
                }
            }
            const int count = (y1 - y0) * (x1 - x0);
            for (int c = 0; c < 4; ++c)
                dst[(y * result.width + x) * 4 + c] = (sum[c] + count / 2) / count;
        }
    }
    result.rgba.reset(dst);
    return result;
}

} // namespace lunar::ui
