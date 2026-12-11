#ifdef __SWITCH__
#include "cloud_game_card.h"
#include "ui_style.h"

#include <utility>

namespace lunar::ui {

CloudGameCard::CloudGameCard(const api::CloudTitle& title,
                             PosterLoader::BatchId poster_batch,
                             Handler on_select, Handler on_focus)
    : brls::Box(brls::Axis::COLUMN), on_focus_(std::move(on_focus)) {
    setWidth(140);
    setHeight(206);
    setPadding(4, 4, 4, 4);
    setMarginRight(17);
    setCornerRadius(10);
    setBorderThickness(3);
    // Borealis requires every custom navigation target to be focusable.
    // A product can acquire its launch ID after the page is already mounted.
    setFocusable(true);
    setHideHighlight(true);

    image_ = new brls::Image();
    image_->setWidth(132);
    image_->setHeight(198);
    image_->setCornerRadius(7);
    image_->setBackgroundColor(uiPalette().surface_alt);
    image_->setScalingType(brls::ImageScalingType::FIT);
    image_->setImageFromRes("img/platform/xbox.png");
    addView(image_);

    caption_ = new brls::Label();
    caption_->setPositionType(brls::PositionType::ABSOLUTE);
    caption_->setPositionLeft(4);
    caption_->setPositionBottom(4);
    caption_->setWidth(132);
    caption_->setHeight(30);
    caption_->setFontSize(15);
    caption_->setSingleLine(true);
    caption_->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    caption_->setVerticalAlign(brls::VerticalAlign::CENTER);
    caption_->setCornerRadius(6);
    addView(caption_);

    updateTitle(title, poster_batch);
    registerClickAction([this, on_select = std::move(on_select)](brls::View*) {
        if (on_select) on_select(title_);
        return true;
    });
    updateChrome(false);
}

void CloudGameCard::updateTitle(const api::CloudTitle& title,
                                PosterLoader::BatchId poster_batch) {
    const bool load = !title.image_url.empty() &&
        (batch_ != poster_batch || title.image_url != title_.image_url);
    title_ = title;
    batch_ = poster_batch;
    caption_->setText(title_.name.empty() ? title_.title_id : title_.name);
    if (load) PosterLoader::instance().load(image_, title_.image_url, poster_batch);
    if (isFocused() && on_focus_) on_focus_(title_);
}

void CloudGameCard::onFocusGained() {
    brls::Box::onFocusGained();
    updateChrome(true);
    if (on_focus_) on_focus_(title_);
}

void CloudGameCard::onFocusLost() {
    brls::Box::onFocusLost();
    updateChrome(false);
}

void CloudGameCard::updateChrome(bool focused) {
    const auto& p = uiPalette();
    setBackgroundColor(p.background);
    setBorderColor(focused ? p.accent : p.background);
    caption_->setBackgroundColor(focused ? p.accent : nvgRGBA(10, 14, 20, 212));
    caption_->setTextColor(focused ? p.background : nvgRGB(255, 255, 255));
}

} // namespace lunar::ui
#endif
