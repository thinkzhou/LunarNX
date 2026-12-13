#pragma once

#include <cstdint>
#include <string>

#ifdef __SWITCH__
#include <borealis.hpp>
#endif

namespace lunar::ui {

// UI-thread API. Two bounded transfers, one decoder, no off-page prefetch.
class PosterLoader {
public:
    using BatchId = uint32_t;

    static PosterLoader& instance();

#ifdef __SWITCH__
    BatchId beginBatch();
    void load(brls::Image* view, const std::string& url, BatchId batch);
    // Detach before retiring a card. Active textures are never evicted.
    void release(brls::Image* view);
    void clear(brls::Image* view);
    void trim();
#endif
    void shutdown();
};

} // namespace lunar::ui
