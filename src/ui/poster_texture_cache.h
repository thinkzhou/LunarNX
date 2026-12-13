#pragma once

#include "poster_decode.h"
#include <array>
#include <cstdint>
#include <list>
#include <unordered_map>
#include <string>
#include <utility>
#include <borealis.hpp>
#include <borealis/core/cache_helper.hpp>
#ifdef BOREALIS_USE_DEKO3D
#include <borealis/platforms/switch/switch_video.hpp>
#include <mutex>
#endif

namespace lunar::ui {

// UI thread only. The pool owns every uploaded handle. A binding stays pinned
// while its card is visible, including underneath an overlay. No View pointers
// survive in this pool, even during delayed Borealis view destruction.
class PosterTextureCache {
    struct Slot {
        int handle = 0;
        size_t bindings = 0;
        uint64_t used = 0;
        std::string url;
    };
    // At 240 x 360 RGBA, two pages use <= 7.91 MiB of pixel payload.
    // Driver alignment and the transient upload are not included.
    std::array<Slot, 24> slots_{};
    uint64_t tick_ = 0;
    const void* context_ = nullptr;

    void checkContext() {
        const auto* current = brls::Application::getNVGContext();
        if (current == context_) return;
        // Never issue a delete against a different NanoVG namespace.
        for (auto& slot : slots_) slot = {};
        context_ = current;
    }

    Slot* bound(int handle) {
        if (handle > 0) {
            for (auto& slot : slots_) if (slot.handle == handle) return &slot;
        }
        return nullptr;
    }

public:
    // Called once per ready image and once per already-cached URL. In the
    // latter case a miss returns zero without allocating or waiting for GPU.
    int acquire(const std::string& url, const DecodedPoster* poster = nullptr) {
        checkContext();
        Slot* victim = nullptr;
        for (auto& slot : slots_) {
            if (slot.handle && slot.url == url) {
                slot.used = ++tick_;
                return slot.handle;
            }
            if (!slot.bindings && (!victim || slot.used < victim->used)) victim = &slot;
        }
        if (!victim || !poster || !poster->rgba || !context_) return 0;
        auto* context = brls::Application::getNVGContext();
        // Allocate first. A failed upload never invalidates a usable cover.
        // Borealis's DkRenderer waits for its graphics queue on pixel upload.
        auto key = url;
        const int handle = nvgCreateImageRGBA(context, poster->width, poster->height, 0,
                                              poster->rgba.get());
        if (handle <= 0) return 0;
        if (victim->handle) nvgDeleteImage(context, victim->handle);
        *victim = {handle, 0, ++tick_, std::move(key)};
        return handle;
    }

    void bind(brls::Image* view, int handle) {
        auto* next = bound(handle);
        if (!next || view->getTexture() == handle) return;
        const auto old = view->getTexture();
        if (auto* previous = bound(old); previous && previous->bindings) {
            --previous->bindings;
        } else if (old > 0 && !view->getFreeTexture()) {
            // innerSetImage releases owned textures, but does not drop a
            // shared resource's cache reference (the initial Xbox badge).
            brls::TextureCache::instance().removeCache(old);
        }
        view->innerSetImage(handle);
        view->setFreeTexture(false);
        ++next->bindings;
    }

    void release(brls::Image* view) {
        checkContext();
        if (auto* slot = bound(view->getTexture()); slot && slot->bindings) {
            view->clear(); // non-owning, no deletion
            --slot->bindings;
        }
    }

    // Explicit eviction outside a successful upload needs its own fence.
    // Call with no poster mutex held. Active images may still be on screen.
    void trim() {
        checkContext();
        if (!context_) return;
        bool idle = false;
        for (auto& slot : slots_) if (slot.handle && !slot.bindings) idle = true;
        if (!idle) return;
#ifdef BOREALIS_USE_DEKO3D
        auto* platform = brls::Application::getPlatform();
        auto* video = platform ? static_cast<brls::SwitchVideoContext*>(platform->getVideoContext()) : nullptr;
        if (!video) return;
        std::lock_guard<std::recursive_mutex> guard(video->getGpuMutex());
        auto queue = video->getQueue();
        if (queue) queue.waitIdle();
#endif
        for (auto& slot : slots_) {
            if (!slot.handle || slot.bindings) continue;
            nvgDeleteImage(brls::Application::getNVGContext(), slot.handle);
            slot = {};
        }
    }
};

} // namespace lunar::ui
