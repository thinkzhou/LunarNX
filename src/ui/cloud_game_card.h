#pragma once

#ifdef __SWITCH__
#include "../api/xbox_api_client.h"
#include "poster_loader.h"

#include <borealis.hpp>
#include <functional>

namespace lunar::ui {

class CloudGameCard : public brls::Box {
public:
    using Handler = std::function<void(const api::CloudTitle&)>;

    CloudGameCard(const api::CloudTitle& title, PosterLoader::BatchId poster_batch,
                  Handler on_select, Handler on_focus);
    void updateTitle(const api::CloudTitle& title, PosterLoader::BatchId poster_batch);
    void releasePoster(bool restore_badge = false);
    void onFocusGained() override;
    void onFocusLost() override;

private:
    void updateChrome(bool focused);

    api::CloudTitle title_;
    Handler on_focus_;
    brls::Image* image_ = nullptr;
    brls::Label* caption_ = nullptr;
    PosterLoader::BatchId batch_ = 0;
};

} // namespace lunar::ui
#endif
