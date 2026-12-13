#ifdef __SWITCH__
#include "main_activity.h"
#include "stream_loading_activity.h"
#include "stream_settings_activity.h"
#include "about_activity.h"
#include "ui_style.h"
#include "poster_loader.h"
#include "cloud_game_card.h"
#include "cloud_library_model.h"
#include "grid_navigation.h"
#include <borealis/views/hint.hpp>
#include "../diagnostics.h"
#include "../platform/network_worker.h"
#include <utility>
#include <vector>
#include <functional>
#include <algorithm>
#include <cctype>

namespace lunar::ui {

namespace {

void compactButton(brls::Button* button, float width) {
    button->setPadding(0, 6, 0, 6);
    button->setHeight(36);
    button->setWidth(width);
    button->setFontSize(16);
}

std::string shortQuery(std::string query) {
    // Reserve space in the header for wide glyphs. Keep the full query for IME.
    size_t glyphs = 0;
    for (size_t i = 0; i < query.size(); ++i) {
        if ((static_cast<unsigned char>(query[i]) & 0xc0) != 0x80 && ++glyphs > 8) {
            return query.substr(0, i) + "…";
        }
    }
    return query;
}

std::string streamStateText(app::StreamState state, const std::string& info) {
    if (!info.empty()) return info;
    switch (state) {
        case app::StreamState::Authenticating:
            return brls::getStr("lunarnx/main/authenticating");
        case app::StreamState::Connecting:
            return brls::getStr("lunarnx/main/connecting");
        case app::StreamState::Streaming:
            return brls::getStr("lunarnx/common/streaming");
        case app::StreamState::Disconnected:
            return brls::getStr("lunarnx/common/disconnected");
        case app::StreamState::Error:
            return brls::getStr("lunarnx/common/connection_failed");
        case app::StreamState::Idle:
        default: return "";
    }
}

}

MainActivity::MainActivity(std::shared_ptr<app::StreamController> ctrl) : ctrl_(std::move(ctrl)) {
    const auto saved = loadStreamSettings();
    stream_width_ = saved.width;
    stream_height_ = saved.height;
    stream_bitrate_kbps_ = saved.bitrate_kbps;
    preferred_game_language_ = saved.preferred_game_language;
    video_backend_ = saved.video_backend;
    post_process_mode_ = saved.post_process_mode;
    dithering_enabled_ = saved.dithering_enabled;
    vibration_enabled_ = saved.vibration_enabled;
    rumble_strength_percent_ = saved.rumble_strength_percent;
    ctrl_->setDefaultVideoBackend(video_backend_);
    ctrl_->setRumbleEnabled(vibration_enabled_);
    ctrl_->setRumbleStrengthPercent(rumble_strength_percent_);
    ctrl_->setPreferredGameLanguage(
        resolvePreferredGameLanguage(preferred_game_language_));
    if (ctrl_->getForceRegionIp().empty()) {
        ctrl_->setForceRegionIp("4.2.2.2");
    }
}

MainActivity::~MainActivity() {
    alive_->store(false);
    PosterLoader::instance().beginBatch();
    for (auto* card : cloud_cards_) card->releasePoster();
    PosterLoader::instance().trim();
    cancelCloudMetadata();
    if (connecting_->load()) {
        auto ctrl = ctrl_;
        lunar::platform::startNetworkWorker("stop-stream", [ctrl]() {
            ctrl->stopStream(false);
        });
    }
}

brls::View* MainActivity::createContentView() {
    lunar::diagnosticLog("ui-main", "MainActivity create has_credentials=%s consoles=%zu",
                         ctrl_->hasCredentials() ? "true" : "false",
                         ctrl_->getConsoles().size());

    const auto& p = uiPalette();

    auto* workspace = new brls::Box(brls::Axis::ROW);
    workspace_ = workspace;
    workspace->setBackgroundColor(p.background);
    workspace->registerAction(brls::getStr("lunarnx/common/back"),
        brls::ControllerButton::BUTTON_B,
        [this](brls::View*) -> bool {
            if (pending_cloud_launch_) {
                pending_cloud_launch_.reset();
                return true;
            }
            if (stream_source_ == StreamSource::Cloud &&
                !cloud_search_query_.empty()) {
                if (canBrowseCloud()) setCloudQuery("");
                return true;
            }
            brls::Application::popActivity(brls::TransitionAnimation::NONE);
            return true;
        });
    workspace->registerAction(brls::getStr("lunarnx/main/search_library"),
        brls::ControllerButton::BUTTON_Y,
        [this](brls::View*) -> bool {
            if (stream_source_ != StreamSource::Cloud) return false;
            if (canBrowseCloud()) promptCloudSearch();
            return true;
        }, true, false);
    workspace->registerAction("", brls::ControllerButton::BUTTON_LB,
        [this](brls::View*) -> bool {
            if (stream_source_ != StreamSource::Cloud) return false;
            stepCloudTab(-1);
            return true;
        }, true, false);
    workspace->registerAction("", brls::ControllerButton::BUTTON_RB,
        [this](brls::View*) -> bool {
            if (stream_source_ != StreamSource::Cloud) return false;
            stepCloudTab(1);
            return true;
        }, true, false);
    workspace->registerAction("", brls::ControllerButton::BUTTON_LT,
        [this](brls::View*) {
            if (stream_source_ != StreamSource::Cloud) return false;
            changeCloudPage(-1);
            return true;
        }, true, false);
    workspace->registerAction("", brls::ControllerButton::BUTTON_RT,
        [this](brls::View*) {
            if (stream_source_ != StreamSource::Cloud) return false;
            changeCloudPage(1);
            return true;
        }, true, false);
    workspace->registerAction("", brls::ControllerButton::BUTTON_X,
        [this](brls::View*) {
            if (stream_source_ != StreamSource::Cloud) return false;
            refreshCurrentSource();
            return true;
        }, true, false);

    auto* sidebar = new brls::Box(brls::Axis::COLUMN);
    sidebar->setWidth(250);
    sidebar->setPadding(24, 18, 24, 18);
    sidebar->setBackgroundColor(p.surface);

    source_xbox_ = makeSidebarButton(
        brls::getStr("lunarnx/common/remote_play"), true, UiIcon::Console);
    source_xbox_->registerClickAction([this](brls::View*) -> bool {
        setStreamSource(StreamSource::Xbox);
        return true;
    });
    sidebar->addView(source_xbox_);
    source_cloud_ = makeSidebarButton(brls::getStr("lunarnx/common/xcloud"),
        false, UiIcon::Cloud);
    source_cloud_->registerClickAction([this](brls::View*) -> bool {
        setStreamSource(StreamSource::Cloud);
        return true;
    });
    sidebar->addView(source_cloud_);

    auto* settings_btn = makeSidebarButton(
        brls::getStr("lunarnx/common/xbox_settings"), false, UiIcon::Settings);
    settings_btn->registerClickAction([this](brls::View*) -> bool {
        openStreamSettings();
        return true;
    });
    sidebar->addView(settings_btn);
    auto* about_btn = makeSidebarButton(brls::getStr("lunarnx/common/about"),
        false, UiIcon::Info);
    about_btn->registerClickAction([](brls::View*) -> bool {
        brls::Application::pushActivity(
            new AboutActivity(), brls::TransitionAnimation::NONE);
        return true;
    });
    sidebar->addView(about_btn);
    auto* sign_out_btn = makeSidebarButton(brls::getStr("lunarnx/common/sign_out"),
        false, UiIcon::SignOut);
    sign_out_btn->registerClickAction([this](brls::View*) -> bool {
        confirmSignOut();
        return true;
    });
    sidebar->addView(sign_out_btn);

    auto* account = new brls::Box(brls::Axis::COLUMN);
    account->setGrow(1.0f);
    account->setJustifyContent(brls::JustifyContent::FLEX_END);
    account->addView(makeMutedLabel(brls::getStr("lunarnx/common/account"), 12));
    gamer_tag_ = new brls::Label();
    gamer_tag_->setFontSize(15);
    gamer_tag_->setTextColor(p.text);
    gamer_tag_->setSingleLine(true);
    account->addView(gamer_tag_);
    sidebar->addView(account);
    workspace->addView(sidebar);

    auto* scroll = new brls::ScrollingFrame();
    scroll_frame_ = scroll;
    scroll->setGrow(1.0f);
    scroll->setBackgroundColor(p.background);
    scroll->setScrollingBehavior(brls::ScrollingBehavior::CENTERED);
    auto* root = new brls::Box(brls::Axis::COLUMN);
    content_root_ = root;
    root->setPadding(24, 42, 32, 42);
    root->setBackgroundColor(p.background);
    scroll->setContentView(root);
    workspace->addView(scroll);

    const bool can_use_console_api = ctrl_->hasCredentials();
    if (ctrl_->isMockMode()) {
        gamer_tag_->setText(brls::getStr("lunarnx/common/mock_mode"));
    } else if (can_use_console_api) {
        std::string gamertag = ctrl_->getGamertag();
        gamer_tag_->setText(gamertag.empty()
            ? brls::getStr("lunarnx/common/signed_in_microsoft")
            : gamertag);
    } else {
        gamer_tag_->setText(brls::getStr("lunarnx/common/not_signed_in"));
    }

    highlightStreamSource();

    auto* content_header = new brls::Box(brls::Axis::ROW);
    content_header_ = content_header;
    content_header->setHeight(68);
    content_header->setAlignItems(brls::AlignItems::CENTER);
    auto* content_labels = new brls::Box(brls::Axis::COLUMN);
    content_labels->setGrow(1.0f);
    auto* title_row = new brls::Box(brls::Axis::ROW);
    title_row->setAlignItems(brls::AlignItems::CENTER);
    content_title_ = new brls::Label();
    content_title_->setFontSize(25);
    content_title_->setTextColor(p.text);
    title_row->addView(content_title_);
    cloud_count_ = makeMutedLabel("", 17);
    cloud_count_->setMarginLeft(16);
    cloud_count_->setVisibility(brls::Visibility::GONE);
    title_row->addView(cloud_count_);
    content_labels->addView(title_row);
    content_subtitle_ = makeMutedLabel("", 13);
    content_labels->addView(content_subtitle_);
    content_header->addView(content_labels);

    auto* refreshBtn = new brls::Button();
    refresh_btn_ = refreshBtn;
    stylePrimaryButton(refreshBtn);
    updateRefreshButtonLabel();
    refreshBtn->registerClickAction([this](brls::View*) -> bool {
        refreshCurrentSource();
        return true;
    });
    content_header->addView(refreshBtn);

    auto* searchBtn = new brls::Button();
    cloud_search_btn_ = searchBtn;
    styleSecondaryButton(searchBtn);
    searchBtn->setMarginLeft(10);
    updateCloudSearchButtonLabel();
    searchBtn->registerClickAction([this](brls::View*) -> bool {
        if (stream_source_ != StreamSource::Cloud) {
            if (status_) {
                status_->setText(brls::getStr("lunarnx/main/switch_to_xcloud"));
            }
            return true;
        }
        promptCloudSearch();
        return true;
    });
    content_header->addView(searchBtn);
    root->addView(content_header);

    cloud_toolbar_ = new brls::Box(brls::Axis::ROW);
    cloud_toolbar_->setHeight(46);
    cloud_toolbar_->setMarginBottom(6);
    cloud_toolbar_->setAlignItems(brls::AlignItems::CENTER);

    auto shoulder = [this](const char* text) {
        auto* label = makeMutedLabel(text, 14);
        label->setWidth(30);
        label->setHeight(22);
        label->setCornerRadius(5);
        label->setBorderThickness(1);
        label->setBorderColor(uiPalette().text_muted);
        label->setVerticalAlign(brls::VerticalAlign::CENTER);
        label->setHorizontalAlign(brls::HorizontalAlign::CENTER);
        cloud_toolbar_->addView(label);
    };
    shoulder("L");
    auto add_cloud_tab = [this](brls::Button*& tab, CloudLibraryFilter filter) {
        tab = new brls::Button();
        compactButton(tab, 135);
        tab->setMarginRight(8);
        tab->registerClickAction([this, filter](brls::View*) -> bool {
            selectCloudTab(filter);
            return true;
        });
        cloud_toolbar_->addView(tab);
    };
    add_cloud_tab(cloud_recent_tab_, CloudLibraryFilter::Recent);
    add_cloud_tab(cloud_new_tab_, CloudLibraryFilter::New);
    add_cloud_tab(cloud_all_tab_, CloudLibraryFilter::All);

    shoulder("R");

    cloud_sort_btn_ = new brls::Button();
    styleSecondaryButton(cloud_sort_btn_);
    compactButton(cloud_sort_btn_, 176);
    cloud_sort_btn_->setMarginLeft(16);
    cloud_sort_btn_->registerClickAction([this](brls::View*) -> bool {
        cycleCloudSort();
        return true;
    });
    cloud_toolbar_->addView(cloud_sort_btn_);
    auto* spacer = new brls::Box();
    spacer->setGrow(1.0f);
    cloud_toolbar_->addView(spacer);
    auto page_button = [this](int direction) {
        auto* button = new brls::Button();
        styleSecondaryButton(button);
        compactButton(button, 55);
        button->setText(direction < 0 ? "ZL" : "ZR");
        button->registerClickAction([this, direction](brls::View*) {
            changeCloudPage(direction);
            return true;
        });
        cloud_toolbar_->addView(button);
        return button;
    };
    cloud_prev_ = page_button(-1);
    cloud_page_label_ = makeMutedLabel("", 17);
    cloud_page_label_->setWidth(104);
    cloud_page_label_->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    cloud_page_label_->setTextColor(p.text);
    cloud_toolbar_->addView(cloud_page_label_);
    cloud_next_ = page_button(1);
    root->addView(cloud_toolbar_);
    updateCloudToolbar();

    console_list_ = new brls::Box(brls::Axis::COLUMN);
    console_list_->setMarginBottom(18);
    root->addView(console_list_);

    if (!ctrl_->getConsoles().empty()) {
        refreshConsoles();
    } else {
        setConsoleListMessage(ctrl_->hasCredentials()
            ? brls::getStr("lunarnx/main/press_find_xbox")
            : brls::getStr("lunarnx/main/sign_in_then_xbox"));
    }

    status_ = new brls::Label();
    status_->setText("");
    status_->setFontSize(13);
    status_->setTextColor(p.text_muted);
    status_->setHeight(34);
    status_->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    status_->setVerticalAlign(brls::VerticalAlign::CENTER);
    root->addView(status_);
    installStateCallback();

    // Do not auto-start home stream in mock mode.
    // Auto-connect races WebRTC setup during first frame layout and can crash
    // Ryubing before the user can open the xCloud library UI.
    if (ctrl_->isMockMode()) {
        lunar::diagnosticLog("ui-main",
                             "Mock mode ready consoles=%zu (auto-connect disabled)",
                             ctrl_->getConsoles().size());
        if (status_) {
            status_->setText(brls::getStr("lunarnx/main/mock_ready"));
        }
    }
    auto* frame = makeAppFrame("Xbox", workspace);
    installCloudFrameViews(frame);
    return frame;
}

void MainActivity::installCloudFrameViews(brls::AppletFrame* frame) {
    // Keep the native battery, clock and context-sensitive action hints. Use
    // the existing rows so that both rows of games still fit at 720p.
    auto attach = [this](brls::View* view) {
        view->setVisibility(brls::Visibility::GONE);
        cloud_frame_views_.push_back(view);
    };
    auto* header = frame->getHeader();
    auto* title = header->getView("brls/applet_frame/title_label");
    if (title && title->getParent()) {
        auto* logo = new brls::Image();
        logo->setWidth(32);
        logo->setHeight(32);
        logo->setMarginTop(13);
        logo->setMarginRight(13);
        logo->setCornerRadius(16);
        logo->setImageFromRes("img/platform/xbox.png");
        attach(logo);
        title->getParent()->addView(logo, 0);
    }
    auto* hints = dynamic_cast<brls::Box*>(header->getView("brls/applet_frame/hint_box"));
    if (hints) {
        auto* brand = new brls::Box(brls::Axis::ROW);
        brand->setAlignItems(brls::AlignItems::CENTER);
        brand->addView(makeMutedLabel("Lunar", 18));
        auto* suffix = makeMutedLabel("NX", 18);
        suffix->setTextColor(uiPalette().accent);
        brand->addView(suffix);
        attach(brand);
        hints->addView(brand);
    }
    auto* clock = frame->getFooter()->getView("brls/hints/time");
    if (clock && clock->getParent()) {
        auto* help = makeMutedLabel(brls::getStr("lunarnx/main/cloud_navigation_hint"), 16);
        help->setMarginLeft(28);
        help->setSingleLine(true);
        attach(help);
        clock->getParent()->addView(help);
    }
}

void MainActivity::onPause() {
    paused_ = true;
    pending_cloud_launch_.reset();
}

void MainActivity::onResume() {
    installStateCallback();
    paused_ = false;
    if (cloud_finish_deferred_ || (cloud_preview_ && !fetching_cloud_->load())) {
        // popActivity restores focus *after* onResume. Defer any replacement
        // of mounted cards until the focus stack has been unwound.
        brls::sync([this, alive = alive_] {
            if (!alive->load() || paused_) return;
            if (cloud_finish_deferred_ && cloud_request_) {
                auto request = cloud_request_;
                finishCloudFetch(request);
            } else if (cloud_preview_ && !fetching_cloud_->load() &&
                       stream_source_ == StreamSource::Cloud && !connecting_->load() &&
                       ctrl_->getState() != app::StreamState::Streaming) {
                refreshCurrentSource(true);
            }
        });
    }
    if (resume_cloud_posters_ && stream_source_ == StreamSource::Cloud &&
        ctrl_->getState() != app::StreamState::Streaming) {
        resume_cloud_posters_ = false;
        cloud_poster_batch_ = PosterLoader::instance().beginBatch();
        for (size_t i = 0; i < cloud_cards_.size(); ++i) {
            cloud_cards_[i]->updateTitle(cloud_model_.items[cloud_page_.begin + i],
                                         cloud_poster_batch_);
        }
        requestCloudMetadata();
    }
}

void MainActivity::installStateCallback() {
    auto alive = alive_;
    auto* status = status_;
    ctrl_->setStateCallback([alive, status](app::StreamState state,
                                            const std::string& info) {
        brls::sync([alive, status, text = streamStateText(state, info)]() {
            if (!alive->load() || !status) return;
            status->setText(text);
        });
    });
}

void MainActivity::openStreamSettings() {
    signout_pending_ = false;

    StreamSettingsSnapshot snapshot;
    snapshot.width = stream_width_;
    snapshot.height = stream_height_;
    snapshot.bitrate_kbps = stream_bitrate_kbps_;
    snapshot.preferred_game_language = preferred_game_language_;
    snapshot.video_backend = video_backend_;
    snapshot.post_process_mode = post_process_mode_;
    snapshot.dithering_enabled = dithering_enabled_;
    snapshot.vibration_enabled = vibration_enabled_;
    snapshot.rumble_strength_percent = rumble_strength_percent_;

    auto alive = alive_;
    brls::Application::pushActivity(
        new StreamSettingsActivity(
            ctrl_, snapshot,
            [this, alive](const StreamSettingsSnapshot& updated) {
                if (!alive->load()) return;
                const bool game_language_changed =
                    preferred_game_language_ != updated.preferred_game_language;
                stream_width_ = updated.width;
                stream_height_ = updated.height;
                stream_bitrate_kbps_ = updated.bitrate_kbps;
                preferred_game_language_ = updated.preferred_game_language;
                ctrl_->setPreferredGameLanguage(
                    resolvePreferredGameLanguage(preferred_game_language_));
                video_backend_ = updated.video_backend;
                post_process_mode_ = updated.post_process_mode;
                dithering_enabled_ = updated.dithering_enabled;
                vibration_enabled_ = updated.vibration_enabled;
                rumble_strength_percent_ = updated.rumble_strength_percent;
                if (status_) {
                    status_->setText(brls::getStr(
                        "lunarnx/main/settings_ready",
                        stream_height_,
                        stream::videoBackendOverlayName(video_backend_)));
                }
                if (game_language_changed) {
                    if (cloud_request_) cloud_request_->cancelled = true;
                    clearCloudPreview();
                    before_search_.reset();
                    restore_cloud_focus_.reset();
                    cancelCloudMetadata();
                    cloud_metadata_.clear();
                    cloud_retry_after_.clear();
                    cloud_page_ = {};
                    cloud_slot_ = 0;
                }
                if (game_language_changed &&
                    stream_source_ == StreamSource::Cloud) {
                    refreshCurrentSource();
                }
            }),
        brls::TransitionAnimation::NONE);
}

bool MainActivity::canBrowseCloud() const {
    return !pending_cloud_launch_ && (!fetching_cloud_->load() || cloud_preview_);
}

void MainActivity::clearCloudPreview() {
    cloud_preview_ = false;
    std::vector<api::CloudTitle>().swap(preview_items_);
    pending_cloud_launch_.reset();
}

void MainActivity::showCloudPreview(const std::shared_ptr<CloudRequest>& request,
                                    CloudLibraryViewModel& model) {
    if (request->finished.load() || request->cancelled.load() ||
        cloud_request_ != request || paused_ || cloud_preview_ ||
        stream_source_ != StreamSource::Cloud ||
        ctrl_->getPreferredGameLanguage() != request->locale) return;
    cloud_preview_ = true;
    cloud_search_btn_->setState(brls::ButtonState::ENABLED);
    if (cloud_first_view_) cloud_filter_ = CloudLibraryFilter::All;
    cloud_model_ = std::move(model);
    if (cloud_filter_ != CloudLibraryFilter::All ||
        !cloud_search_query_.empty() ||
        cloud_sort_ != CloudLibrarySort::RecentFirst) {
        rebuildCloudList();
    } else {
        updateCloudToolbar();
        renderCloudPage();
    }
    if (!cloud_cards_.empty() && (source_cloud_->isFocused() ||
        refresh_btn_->isFocused())) focusCloudCard();
    const auto elapsed = std::chrono::steady_clock::now() - request->start;
    lunar::diagnosticLog("xcloud-perf", "preview_ms=%lld cards=%zu",
        static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
            elapsed).count()), cloud_cards_.size());
}

void MainActivity::finishCloudFetch(const std::shared_ptr<CloudRequest>& request) {
    if (cloud_request_ != request) return;
    // Borealis retains the previous activity's raw focus pointer while covered.
    if (paused_) {
        cloud_finish_deferred_ = true;
        return;
    }
    cloud_finish_deferred_ = false;
    fetching_cloud_->store(false);
    cloud_request_.reset();
    const bool ok = request->ok;
    const bool cache_hit = request->cache_hit;
    const bool restored_cache = request->restored_cache;
    const auto& error = request->error;
    const bool used_cached_fallback = ok && !error.empty();
    setFetchControlsEnabled(true);
    lunar::diagnosticLog("ui-main", "Find xCloud UI update ok=%s",
                         ok ? "true" : "false");
    if (ctrl_->getPreferredGameLanguage() != request->locale) {
        clearCloudPreview();
        if (stream_source_ == StreamSource::Cloud)
            refreshCurrentSource(true);
        return;
    }
    if (pending_cloud_launch_ && stream_source_ == StreamSource::Cloud) {
        auto launch = std::move(*pending_cloud_launch_);
        pending_cloud_launch_.reset();
        startCloudTitleStream(launch.title_id, launch.name);
        return;
    }
    if (request->cancelled && stream_source_ == StreamSource::Cloud) {
        refreshCurrentSource(true);
        return;
    }
    const bool preview = cloud_preview_;
    const bool grid_focused = preview && console_list_->isChildFocused();
    if (preview && cloud_first_view_) {
        cloud_filter_ = CloudLibraryFilter::Recent;
    } else if (preview && !cloud_model_.items.empty()) {
        restore_cloud_focus_ = cloudAnchorFor(
            cloud_model_, cloud_page_, cloud_slot_);
    }
    clearCloudPreview();
    if (ok && !used_cached_fallback && !cache_hit) {
        cloud_metadata_.clear();
        cloud_retry_after_.clear();
    }
    if (stream_source_ != StreamSource::Cloud) return;
    if (ok || restored_cache) {
        rebuildCloudList();
        if (grid_focused || (!preview && (source_cloud_->isFocused() ||
            refresh_btn_->isFocused()))) {
            focusCloudCard();
        }
        const bool partial = ctrl_->cloudLibraryPartial();
        if (status_) {
            if (partial) {
                status_->setText(brls::getStr("lunarnx/main/cloud_partial"));
            } else if (used_cached_fallback || restored_cache) {
                status_->setText(brls::getStr("lunarnx/main/cloud_cache_refresh_failed"));
            } else if (cache_hit) {
                status_->setText(brls::getStr("lunarnx/main/cloud_cache_loaded"));
            }
        }
        const auto elapsed = std::chrono::steady_clock::now() - request->start;
        lunar::diagnosticLog("xcloud-perf",
            "cards_ready_ms=%lld cache=%d fallback=%d partial=%d",
            static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()),
            cache_hit, used_cached_fallback || restored_cache, partial);
    } else {
        if (status_) {
            status_->setText(
                brls::getStr("lunarnx/main/load_cloud_failed"));
        }
        setConsoleListMessage(
            error.empty()
                ? brls::getStr("lunarnx/main/cloud_entitlement_failed")
                : error);
    }
}

void MainActivity::refreshCurrentSource(bool prefer_cache) {
    signout_pending_ = false;
    if (fetching_cloud_->load() || fetching_consoles_->load()) return;

    if (stream_source_ == StreamSource::Cloud) {
        lunar::diagnosticLog(
            "ui-main", "Find xCloud click has_credentials=%s cloud=%s fetching=%s",
            ctrl_->hasCredentials() ? "true" : "false",
            ctrl_->hasCloudAccess() ? "true" : "false",
            fetching_cloud_->load() ? "true" : "false");
        if (!ctrl_->hasCredentials()) {
            if (status_) status_->setText(brls::getStr("lunarnx/main/sign_in_cloud"));
            return;
        }
        if (fetching_cloud_->exchange(true)) return;

        if (!cloud_preview_) {
            content_title_->setText(brls::getStr("lunarnx/common/xbox_cloud_gaming"));
            cloud_count_->setText("");
            if (status_) status_->setText(brls::getStr("lunarnx/main/loading_cloud"));
            setFetchControlsEnabled(false);
            setListLoading(
                ctrl_->hasCloudAccess()
                    ? brls::getStr("lunarnx/main/loading_cloud_library")
                    : brls::getStr("lunarnx/main/refreshing_cloud_access"),
                brls::getStr("lunarnx/main/cloud_fetch_detail"));
        } else {
            refresh_btn_->setState(brls::ButtonState::DISABLED);
        }
        auto request = cloud_request_ = std::make_shared<CloudRequest>();
        auto alive = alive_;
        auto ctrl = ctrl_;
        request->locale = ctrl->getPreferredGameLanguage();
        auto* self = this;
        bool started = lunar::platform::startNetworkWorker(
            "find-xcloud", [alive, ctrl, self, prefer_cache, request]() {
                auto cancelled = [alive, request] {
                    return !alive->load() || request->cancelled.load() ||
                        platform::networkWorkersShuttingDown();
                };
                auto on_directory = [alive, self, request, cancelled](
                                        const std::vector<api::CloudTitle>& titles) {
                    if (cancelled()) return;
                    // Build the temporary, deduplicated list on this worker.
                    // The UI receives a single owned model, never borrowed rows.
                    auto model = std::make_shared<CloudLibraryViewModel>(
                        buildCloudLibraryViewModel(titles, {}, {}, {}, CloudLibraryFilter::All,
                                                   CloudLibrarySort::RecentFirst));
                    if (model->items.empty() || cancelled()) return;
                    brls::sync([alive, self, request, model] {
                        if (alive->load()) self->showCloudPreview(request, *model);
                    });
                };
                try {
                    request->cache_hit = prefer_cache && ctrl->restoreCloudTitlesFromCache();
                    if (!alive->load()) return;
                    request->ok = request->cache_hit || ctrl->fetchCloudTitles(true, on_directory, cancelled);
                    request->error = ctrl->getCloudTitleFetchError();
                    request->restored_cache = !request->ok && !cancelled() && !prefer_cache &&
                        ctrl->restoreCloudTitlesFromCache();
                } catch (...) {
                    lunar::diagnosticLog("ui-main", "cloud library worker exception");
                }
                request->finished = true;
                if (!alive->load() || platform::networkWorkersShuttingDown()) return;
                brls::sync([self, alive, request] {
                    if (alive->load()) self->finishCloudFetch(request);
                });
            });
        if (!started) {
            cloud_request_.reset();
            clearCloudPreview();
            fetching_cloud_->store(false);
            setFetchControlsEnabled(true);
            if (status_) {
                status_->setText(brls::getStr("lunarnx/main/cloud_request_failed"));
            }
            setConsoleListMessage(brls::getStr("lunarnx/main/network_worker_failed"));
        }
        return;
    }

    lunar::diagnosticLog(
        "ui-main", "Find My Xbox click has_credentials=%s mock=%s fetching=%s",
        ctrl_->hasCredentials() ? "true" : "false",
        ctrl_->isMockMode() ? "true" : "false",
        fetching_consoles_->load() ? "true" : "false");
    if (!ctrl_->hasCredentials()) {
        if (status_) status_->setText(brls::getStr("lunarnx/main/sign_in_xbox"));
        return;
    }
    if (fetching_consoles_->exchange(true)) return;

    if (status_) status_->setText(brls::getStr("lunarnx/main/looking_consoles"));
    setFetchControlsEnabled(false);
    setListLoading(brls::getStr("lunarnx/main/searching_consoles"),
                   brls::getStr("lunarnx/main/console_fetch_detail"));

    auto alive = alive_;
    auto ctrl = ctrl_;
    auto fetching = fetching_consoles_;
    auto* self = this;
    bool started = lunar::platform::startNetworkWorker(
        "find-xbox", [alive, ctrl, fetching, self]() {
            bool ok = ctrl->fetchConsoles();
            std::string error = ctrl->getConsoleFetchError();
            lunar::diagnosticLog("ui-main", "Find My Xbox worker done ok=%s error=%s",
                                 ok ? "true" : "false", error.c_str());
            brls::sync([self, alive, fetching, ok, error = std::move(error)]() {
                fetching->store(false);
                if (!alive->load()) return;
                self->setFetchControlsEnabled(true);
                if (self->stream_source_ != StreamSource::Xbox) {
                    // A source change while console discovery owned the worker
                    // must still start the deferred cloud cache lookup.
                    if (!self->ctrl_->hasCloudTitles()) self->refreshCurrentSource(true);
                    return;
                }
                if (ok) {
                    self->refreshConsoles();
                } else {
                    if (self->status_) {
                        self->status_->setText(
                            brls::getStr("lunarnx/main/load_consoles_failed"));
                    }
                    self->setConsoleListMessage(
                        error.empty()
                            ? brls::getStr("lunarnx/main/consoles_empty")
                            : error);
                }
            });
        });
    if (!started) {
        fetching_consoles_->store(false);
        setFetchControlsEnabled(true);
        if (status_) {
            status_->setText(brls::getStr("lunarnx/main/console_request_failed"));
        }
        setConsoleListMessage(brls::getStr("lunarnx/main/network_worker_failed"));
    }
}

void MainActivity::startConsoleStream(const std::string& server_id,
                                      const std::string& console_name) {
    signout_pending_ = false;
    if (!status_) return;
    if (connecting_->exchange(true)) {
        lunar::diagnosticLog("ui-main", "Connect ignored: startup already active");
        return;
    }
    const auto stream_state = ctrl_->getState();
    if (stream_state == app::StreamState::Connecting ||
        stream_state == app::StreamState::Streaming) {
        connecting_->store(false);
        lunar::diagnosticLog("ui-main", "Connect ignored state=%d connecting=%s",
                             static_cast<int>(stream_state),
                             connecting_->load() ? "true" : "false");
        return;
    }

    PosterLoader::instance().beginBatch();

    lunar::diagnosticLog("ui-main", "Connect begin server=%s name=%s",
                         server_id.c_str(), console_name.c_str());
    status_->setText(brls::getStr("lunarnx/main/connecting_to", console_name));

    StreamLaunchRequest request;
    request.target = StreamLaunchTarget::HomeConsole;
    request.target_id = server_id;
    request.display_name = console_name;
    request.width = stream_width_;
    request.height = stream_height_;
    request.bitrate_kbps = stream_bitrate_kbps_;
    request.options.video_backend = video_backend_;
    request.options.post_process_mode = post_process_mode_;
    request.options.dithering_enabled = dithering_enabled_;

    auto alive = alive_;
    auto connecting = connecting_;
    auto* status = status_;
    auto completion = [alive, connecting, status, console_name](
                          StreamLaunchResult result, const std::string& detail) {
        connecting->store(false);
        if (!alive->load() || !status) return;
        if (result == StreamLaunchResult::Started) {
            status->setText(brls::getStr("lunarnx/main/streaming_title", console_name));
        } else if (result == StreamLaunchResult::Cancelled) {
            status->setText(brls::getStr("lunarnx/main/startup_cancelled"));
        } else {
            status->setText(detail.empty()
                ? brls::getStr("lunarnx/main/console_connection_failed", console_name)
                : brls::getStr("lunarnx/main/console_retry_detail", detail));
        }
    };

    brls::Application::pushActivity(
        new StreamLoadingActivity(ctrl_, std::move(request), std::move(completion)),
        brls::TransitionAnimation::NONE);
}

void MainActivity::refreshConsoles() {
    if (!console_list_) return;
    const auto& p = uiPalette();
    console_list_->setVisibility(brls::Visibility::VISIBLE);
    PosterLoader::instance().beginBatch();
    prepareConsoleListForReplacement(refresh_btn_);

    auto consoles = ctrl_->getConsoles();
    if (consoles.empty()) {
        setConsoleListMessage(ctrl_->getConsoleFetchError().empty()
            ? brls::getStr("lunarnx/main/no_consoles")
            : ctrl_->getConsoleFetchError());
        return;
    }

    if (status_) {
        status_->setText(brls::getStr("lunarnx/main/consoles_found",
                                      consoles.size()));
    }

    std::vector<std::vector<brls::View*>> navigation_rows;
    if (refresh_btn_) navigation_rows.push_back({refresh_btn_});
    for (auto& c : consoles) {
        bool on = c.power_state == "On";
        bool can_connect = on || c.power_state == "ConnectedStandby";

        auto* item = makeUiCard(brls::Axis::ROW);
        item->setHeight(92);
        item->setPadding(8, 16, 8, 16);
        item->setMarginBottom(12);
        item->setAlignItems(brls::AlignItems::CENTER);
        item->setFocusable(can_connect);
        item->setHighlightCornerRadius(10);
        auto* glyph = new ConsoleGlyphView(c.console_type, can_connect);
        glyph->setWidth(82);
        glyph->setHeight(72);
        item->addView(glyph);

        auto* details = new brls::Box(brls::Axis::COLUMN);
        details->setGrow(1.0f);
        details->setPadding(6, 16, 6, 16);

        auto* name = new brls::Label();
        name->setText(c.name.empty()
            ? brls::getStr("lunarnx/main/xbox_console")
            : c.name);
        name->setFontSize(20);
        name->setTextColor(p.text);
        name->setSingleLine(true);
        name->setVerticalAlign(brls::VerticalAlign::CENTER);
        details->addView(name);

        auto* meta = makeMutedLabel(
                (c.console_type.empty() ? "Xbox" : c.console_type) +
                "  /  " +
                (on ? brls::getStr("lunarnx/common/ready")
                    : (can_connect ? brls::getStr("lunarnx/common/standby")
                                   : brls::getStr("lunarnx/common/offline"))),
            14);
        meta->setHeight(28);
        meta->setVerticalAlign(brls::VerticalAlign::CENTER);
        details->addView(meta);

        item->addView(details);

        std::string server_id = c.id;
        std::string console_name = c.name.empty()
            ? brls::getStr("lunarnx/main/xbox_console")
            : c.name;
        if (can_connect) {
            item->registerClickAction(
                [this, server_id, console_name](brls::View*) -> bool {
                    startConsoleStream(server_id, console_name);
                    return true;
                });
        }

        console_list_->addView(item);
        if (can_connect) navigation_rows.push_back({item});
    }
    wireVerticalGridNavigation(navigation_rows);
}

void MainActivity::setConsoleListMessage(const std::string& message) {
    if (!console_list_) return;
    console_list_->setVisibility(brls::Visibility::VISIBLE);
    PosterLoader::instance().beginBatch();
    prepareConsoleListForReplacement(
        stream_source_ == StreamSource::Cloud ? source_cloud_ : source_xbox_);

    const auto& p = uiPalette();
    auto* card = makeUiCard(brls::Axis::COLUMN);
    card->setHeight(148);
    card->setJustifyContent(brls::JustifyContent::CENTER);
    card->setAlignItems(brls::AlignItems::CENTER);

    auto* eyebrow = new brls::Label();
    eyebrow->setText(stream_source_ == StreamSource::Cloud
        ? brls::getStr("lunarnx/main/cloud_section")
        : brls::getStr("lunarnx/main/remote_section"));
    eyebrow->setFontSize(12);
    eyebrow->setTextColor(p.accent);
    eyebrow->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    card->addView(eyebrow);

    auto* label = new brls::Label();
    label->setText(message);
    label->setFontSize(14);
    label->setTextColor(p.text_muted);
    label->setHorizontalAlign(brls::HorizontalAlign::CENTER);
    card->addView(label);
    console_list_->addView(card);
}

void MainActivity::setListLoading(const std::string& title,
                                  const std::string& detail) {
    if (!console_list_) return;
    console_list_->setVisibility(brls::Visibility::VISIBLE);
    PosterLoader::instance().beginBatch();
    prepareConsoleListForReplacement(
        stream_source_ == StreamSource::Cloud ? source_cloud_ : source_xbox_);

    const auto& p = uiPalette();
    auto* card = makeUiCard(brls::Axis::ROW);
    card->setHeight(168);
    card->setPadding(24, 30, 24, 30);
    card->setAlignItems(brls::AlignItems::CENTER);

    auto* spinner = new brls::ProgressSpinner();
    spinner->setWidth(76);
    spinner->setHeight(76);
    card->addView(spinner);

    auto* copy = new brls::Box(brls::Axis::COLUMN);
    copy->setGrow(1.0f);
    copy->setPadding(8, 0, 8, 28);

    auto* eyebrow = new brls::Label();
    eyebrow->setText(stream_source_ == StreamSource::Cloud
        ? brls::getStr("lunarnx/main/cloud_section")
        : brls::getStr("lunarnx/main/remote_section"));
    eyebrow->setFontSize(12);
    eyebrow->setTextColor(p.accent);
    copy->addView(eyebrow);

    auto* title_label = new brls::Label();
    title_label->setText(title);
    title_label->setFontSize(20);
    title_label->setTextColor(p.text);
    copy->addView(title_label);

    auto* detail_label = new brls::Label();
    detail_label->setText(detail);
    detail_label->setFontSize(13);
    detail_label->setTextColor(p.text_muted);
    copy->addView(detail_label);

    card->addView(copy);
    console_list_->addView(card);
}

void MainActivity::setFetchControlsEnabled(bool enabled) {
    const auto state = enabled
        ? brls::ButtonState::ENABLED
        : brls::ButtonState::DISABLED;
    if (refresh_btn_) refresh_btn_->setState(state);
    if (cloud_search_btn_) cloud_search_btn_->setState(state);
}

void MainActivity::prepareConsoleListForReplacement(brls::View* preferred_focus) {
    if (!console_list_) return;

    if (console_list_->isChildFocused()) {
        brls::View* stable_focus = preferred_focus;
        if (!stable_focus) {
            stable_focus = stream_source_ == StreamSource::Cloud
                ? static_cast<brls::View*>(source_cloud_)
                : static_cast<brls::View*>(source_xbox_);
        }
        if (stable_focus) brls::Application::giveFocus(stable_focus);
    }

    // Clear routes even for hidden tabs before detaching dynamic views.
    cancelCloudMetadata();
    // Retire bindings before delayed view destruction so the next page
    // can reuse them immediately, while no jobs hold a stale view lock.
    for (auto* card : cloud_cards_) card->releasePoster();
    cloud_cards_.clear();
    if (stream_source_ != StreamSource::Cloud) PosterLoader::instance().trim();
    if (cloud_toolbar_) {
        wireVerticalGridNavigation({{refresh_btn_, cloud_search_btn_},
                                    cloudToolbarControls()});
    }
    if (stream_source_ == StreamSource::Xbox) {
        wireVerticalGridNavigation({{refresh_btn_}});
    } else {
        cloud_page_label_->setText("–");
        cloud_prev_->setState(brls::ButtonState::DISABLED);
        cloud_next_->setState(brls::ButtonState::DISABLED);
    }
    console_list_->clearViews();
}

void MainActivity::confirmSignOut() {
    auto* dialog = new brls::Dialog(
        brls::getStr("lunarnx/common/sign_out_confirm_message"));
    dialog->addButton(brls::getStr("lunarnx/common/cancel"), []() {});
    dialog->addButton(brls::getStr("lunarnx/common/sign_out"),
        [this]() { resetToAuthActivity(); });
    dialog->open();
}

void MainActivity::resetToAuthActivity() {
    if (signout_running_.exchange(true)) return;
    alive_->store(false);
    if (status_) status_->setText(brls::getStr("lunarnx/main/signing_out"));

    auto ctrl = ctrl_;
    bool started = lunar::platform::startNetworkWorker("sign-out", [ctrl]() {
        ctrl->signOut();
        brls::sync([]() {
            // Return from the Xbox account scope to platform selection.
            brls::Application::popActivity(brls::TransitionAnimation::NONE);
        });
    });
    if (!started) {
        signout_running_ = false;
        if (status_) {
            status_->setText(brls::getStr("lunarnx/main/sign_out_worker_failed"));
        }
    }
}



void MainActivity::setStreamSource(StreamSource source) {
    pending_cloud_launch_.reset();
    signout_pending_ = false;
    stream_source_ = source;
    const bool cloud = source == StreamSource::Cloud;
    for (auto* view : cloud_frame_views_) {
        view->setVisibility(cloud ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
    }
    cloud_count_->setVisibility(cloud ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
    cloud_count_->setText("");
    content_root_->setPadding(cloud ? 4 : 24, 42, cloud ? 0 : 32, 42);
    content_header_->setHeight(cloud ? 50 : 68);
    console_list_->setMarginBottom(cloud ? 0 : 18);
    status_->setHeight(cloud ? 26 : 34);
    status_->setSingleLine(cloud);
    status_->setFontSize(cloud ? 15 : 13);
    status_->setText("");
    if (scroll_frame_) scroll_frame_->setContentOffsetY(0, false);
    highlightStreamSource();
    updateRefreshButtonLabel();
    updateCloudToolbar();
    if (!console_list_) return;

    if (source == StreamSource::Cloud) {
        if (cloud_preview_) {
            rebuildCloudList();
            focusCloudCard();
            if (!fetching_cloud_->load()) refreshCurrentSource(true);
            return;
        }
        if (fetching_cloud_->load()) {
            setListLoading(brls::getStr("lunarnx/main/loading_cloud_library"),
                           brls::getStr("lunarnx/main/cloud_fetch_detail"));
            return;
        }
        if (ctrl_->hasCloudTitles()) {
            rebuildCloudList();
            focusCloudCard();
            return;
        }
        if (ctrl_->hasCredentials() && !fetching_consoles_->load()) {
            refreshCurrentSource(true);
            return;
        }
        if (!ctrl_->hasCloudAccess()) {
            setConsoleListMessage(brls::getStr("lunarnx/main/xcloud_token_missing"));
            return;
        }
        setConsoleListMessage(brls::getStr("lunarnx/main/press_find_xcloud"));
        return;
    }

    // Xbox home
    if (fetching_consoles_->load()) {
        setListLoading(brls::getStr("lunarnx/main/searching_consoles"),
                       brls::getStr("lunarnx/main/console_fetch_detail"));
        return;
    }
    if (!ctrl_->getConsoles().empty()) {
        refreshConsoles();
    } else {
        setConsoleListMessage(ctrl_->hasCredentials()
            ? brls::getStr("lunarnx/main/press_find_xbox")
            : brls::getStr("lunarnx/main/sign_in_then_xbox"));
    }
}

void MainActivity::highlightStreamSource() {
    if (source_xbox_) {
        source_xbox_->setState(brls::ButtonState::ENABLED);
        setSidebarButtonActive(source_xbox_,
            stream_source_ == StreamSource::Xbox);
    }
    if (source_cloud_) {
        source_cloud_->setState(brls::ButtonState::ENABLED);
        setSidebarButtonActive(source_cloud_,
            stream_source_ == StreamSource::Cloud);
    }
}

void MainActivity::updateRefreshButtonLabel() {
    if (refresh_btn_) {
        if (stream_source_ == StreamSource::Cloud) {
            styleSecondaryButton(refresh_btn_);
            compactButton(refresh_btn_, 154);
            refresh_btn_->setText(brls::Hint::getKeyIcon(brls::ControllerButton::BUTTON_X) +
                                  "  " + brls::getStr("lunarnx/main/refresh_library"));
        } else {
            stylePrimaryButton(refresh_btn_);
            refresh_btn_->setWidth(brls::View::AUTO);
            refresh_btn_->setPadding(15, 25, 15, 25);
            refresh_btn_->setFontSize(18);
            refresh_btn_->setText(brls::getStr("lunarnx/main/find_xbox"));
        }
    }
    if (content_title_) {
        content_title_->setText(stream_source_ == StreamSource::Cloud
            ? brls::getStr("lunarnx/common/xbox_cloud_gaming")
            : brls::getStr("lunarnx/main/your_consoles"));
    }
    if (content_subtitle_) {
        content_subtitle_->setVisibility(stream_source_ == StreamSource::Cloud
            ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
        content_subtitle_->setText(stream_source_ == StreamSource::Cloud
            ? "" : brls::getStr("lunarnx/main/console_subtitle"));
    }
    updateCloudSearchButtonLabel();
}

void MainActivity::updateCloudSearchButtonLabel() {
    if (!cloud_search_btn_) return;
    const bool searching = stream_source_ == StreamSource::Cloud && !cloud_search_query_.empty();
    workspace_->updateActionHint(brls::ControllerButton::BUTTON_B, brls::getStr(
        searching ? "lunarnx/main/clear_cloud_search" : "lunarnx/common/back"));
    if (stream_source_ != StreamSource::Cloud) {
        cloud_search_btn_->setVisibility(brls::Visibility::GONE);
        return;
    }
    cloud_search_btn_->setVisibility(brls::Visibility::VISIBLE);
    compactButton(cloud_search_btn_, 226);
    cloud_search_btn_->setText(brls::Hint::getKeyIcon(brls::ControllerButton::BUTTON_Y) +
        "  " + (cloud_search_query_.empty()
        ? brls::getStr("lunarnx/main/search_library")
        : brls::getStr("lunarnx/main/search_query", shortQuery(cloud_search_query_))));
}

void MainActivity::updateCloudToolbar() {
    if (!cloud_toolbar_) return;
    const bool cloud = stream_source_ == StreamSource::Cloud;
    cloud_toolbar_->setVisibility(
        cloud ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
    if (!cloud) return;
    const auto update_tab = [this](brls::Button* tab, CloudLibraryFilter filter) {
        const bool selected = cloud_filter_ == filter && cloud_search_query_.empty();
        tab->setText(brls::getStr(cloudLibraryFilterKey(filter)));
        styleQuietButton(tab);
        compactButton(tab, 135);
        tab->setTextColor(selected ? uiPalette().accent : uiPalette().text_muted);
        tab->setLineColor(uiPalette().accent);
        tab->setLineBottom(selected ? 3 : 0);
    };
    update_tab(cloud_all_tab_, CloudLibraryFilter::All);
    update_tab(cloud_recent_tab_, CloudLibraryFilter::Recent);
    update_tab(cloud_new_tab_, CloudLibraryFilter::New);
    cloud_sort_btn_->setText(brls::getStr(
        "lunarnx/main/sort_by", brls::getStr(cloudLibrarySortKey(cloud_sort_))));
}

std::vector<brls::View*> MainActivity::cloudToolbarControls() const {
    return {cloud_recent_tab_, cloud_new_tab_, cloud_all_tab_, cloud_sort_btn_,
            cloud_prev_, cloud_next_};
}

void MainActivity::selectCloudTab(CloudLibraryFilter filter) {
    if (stream_source_ != StreamSource::Cloud || !canBrowseCloud()) return;
    before_search_.reset();
    cloud_search_query_.clear();
    updateCloudSearchButtonLabel();
    cloud_filter_ = filter;
    cloud_first_view_ = false;
    cloud_page_ = {};
    cloud_slot_ = 0;
    rebuildCloudList();
    focusCloudCard();
}

void MainActivity::stepCloudTab(int direction) {
    auto filter = nextCloudLibraryFilter(cloud_filter_);
    if (direction < 0) filter = nextCloudLibraryFilter(filter);
    selectCloudTab(filter);
}

void MainActivity::cycleCloudSort() {
    if (stream_source_ != StreamSource::Cloud || !canBrowseCloud()) return;
    cloud_first_view_ = false;
    cloud_sort_ = nextCloudLibrarySort(cloud_sort_);
    cloud_page_ = {};
    cloud_slot_ = 0;
    rebuildCloudList();
    focusCloudCard();
}

void MainActivity::changeCloudPage(int direction) {
    if (stream_source_ != StreamSource::Cloud || !canBrowseCloud() ||
        cloud_cards_.empty()) return;
    if (direction < 0 && cloud_page_.hasPrevious()) --cloud_page_.index;
    else if (direction > 0 && cloud_page_.hasNext()) ++cloud_page_.index;
    else return;

    cloud_first_view_ = false;
    // Paging does not re-copy, filter or sort the controller's entire library.
    renderCloudPage();
    focusCloudCard();
}

void MainActivity::focusCloudCard() {
    if (!cloud_cards_.empty()) {
        brls::Application::giveFocus(cloud_cards_[cloud_page_.focusSlot(cloud_slot_)]);
    } else {
        auto* tab = cloud_filter_ == CloudLibraryFilter::Recent ? cloud_recent_tab_
            : cloud_filter_ == CloudLibraryFilter::New ? cloud_new_tab_ : cloud_all_tab_;
        brls::Application::giveFocus(cloud_search_query_.empty() ? tab : cloud_search_btn_);
    }
}

void MainActivity::rebuildCloudList() {
    if (cloud_preview_) {
        // Only create a second list if a user changes the view before enrichment.
        if (preview_items_.empty()) preview_items_ = std::move(cloud_model_.items);
        cloud_model_ = buildCloudLibraryViewModel(preview_items_, {}, {}, cloud_search_query_,
                                                  cloud_filter_, cloud_sort_);
        updateCloudToolbar();
        renderCloudPage();
        return;
    }
    auto titles = ctrl_->getCloudTitles();
    if (titles.empty()) {
        updateCloudToolbar();
        const auto error = ctrl_->getCloudTitleFetchError();
        setConsoleListMessage(error.empty()
            ? brls::getStr("lunarnx/main/no_cloud_found") : error);
        return;
    }
    auto recent = ctrl_->getRecentCloudTitles();
    auto newly = ctrl_->getNewCloudTitles();
    // Store-only entries can gain a launch ID on the first visit. Resolve the
    // same identity in the category lists before matching them to the catalog.
    if (!cloud_metadata_.empty()) {
        for (auto* list : {&titles, &recent, &newly}) {
            for (auto& title : *list) {
                const auto it = cloud_metadata_.find(title.product_id);
                if (it != cloud_metadata_.end()) applyCloudMetadata(title, it->second);
            }
        }
    }
    auto build = [&] {
        return buildCloudLibraryViewModel(titles, recent, newly, cloud_search_query_,
                                          cloud_filter_, cloud_sort_);
    };
    cloud_model_ = build();
    if (cloud_first_view_ && cloud_filter_ == CloudLibraryFilter::Recent &&
        cloud_search_query_.empty() && cloud_model_.items.empty()) {
        cloud_filter_ = CloudLibraryFilter::All;
        cloud_model_ = build();
    }
    cloud_first_view_ = false;
    updateCloudToolbar();
    renderCloudPage();
}

void MainActivity::renderCloudPage() {
    const auto mount_start = std::chrono::steady_clock::now();
    if (restore_cloud_focus_) {
        const size_t index = resolveCloudAnchor(cloud_model_, *restore_cloud_focus_);
        cloud_page_.index = index / kCloudPageSize;
        cloud_slot_ = index % kCloudPageSize;
        restore_cloud_focus_.reset();
    }
    cloud_page_ = cloudPageFor(cloud_model_.items.size(), cloud_page_.index);
    const bool searching = !cloud_search_query_.empty();
    const auto heading = brls::getStr(searching
        ? "lunarnx/main/search_results" : "lunarnx/common/xbox_cloud_gaming");
    content_title_->setText(heading);
    cloud_count_->setText(brls::getStr(cloud_preview_ ? "lunarnx/main/cloud_preview_count" :
        "lunarnx/main/cloud_count", cloud_model_.total_matches));
    if (status_) status_->setText("");
    if (!cloud_page_.count) {
        if (cloud_preview_) {
            cloud_count_->setText("");
            setListLoading(brls::getStr("lunarnx/main/cloud_enriching"),
                           brls::getStr("lunarnx/main/cloud_enriching_detail"));
            return;
        }
        setConsoleListMessage(searching
            ? brls::getStr("lunarnx/main/no_search_matches", cloud_search_query_)
            : brls::getStr("lunarnx/main/empty_cloud_tab"));
        return;
    }

    cloud_poster_batch_ = PosterLoader::instance().beginBatch();
    auto* selected_tab = cloud_filter_ == CloudLibraryFilter::Recent
        ? cloud_recent_tab_
        : cloud_filter_ == CloudLibraryFilter::New ? cloud_new_tab_ : cloud_all_tab_;
    prepareConsoleListForReplacement(selected_tab);
    if (scroll_frame_) scroll_frame_->setContentOffsetY(0, false);
    cloud_page_label_->setText(std::to_string(cloud_page_.index + 1) + " / " +
                               std::to_string(cloud_page_.count));
    cloud_prev_->setState(cloud_page_.hasPrevious()
        ? brls::ButtonState::ENABLED : brls::ButtonState::DISABLED);
    cloud_next_->setState(cloud_page_.hasNext()
        ? brls::ButtonState::ENABLED : brls::ButtonState::DISABLED);

    std::vector<std::vector<brls::View*>> rows{
        {refresh_btn_, cloud_search_btn_}, cloudToolbarControls()};
    for (size_t start = cloud_page_.begin; start < cloud_page_.end; start += kCloudColumns) {
        auto* row = new brls::Box(brls::Axis::ROW);
        row->setHeight(212);
        rows.emplace_back();
        const auto end = std::min(start + kCloudColumns, cloud_page_.end);
        for (size_t i = start; i < end; ++i) {
            auto* card = new CloudGameCard(
                cloud_model_.items[i], cloud_poster_batch_,
                [this](const api::CloudTitle& title) {
                    if (title.title_id.empty()) {
                        status_->setText(brls::getStr("lunarnx/main/title_unavailable"));
                        return;
                    }
                    startCloudTitleStream(title.title_id,
                        title.name.empty() ? title.title_id : title.name);
                },
                [this, slot = i - cloud_page_.begin](const api::CloudTitle& title) {
                    if (cloud_preview_ && slot != cloud_slot_) cloud_first_view_ = false;
                    cloud_slot_ = slot;
                    std::string detail = title.name.empty() ? title.title_id : title.name;
                    if (!title.publisher.empty()) detail += "   ·   " + title.publisher;
                    if (title.is_recent) detail += "   ·   " + brls::getStr("lunarnx/main/badge_recent");
                    if (status_) status_->setText(detail);
                });
            row->addView(card);
            rows.back().push_back(card);
            cloud_cards_.push_back(card);
        }
        console_list_->addView(row);
    }
    wireVerticalGridNavigation(rows);
    const auto mount = std::chrono::steady_clock::now() - mount_start;
    lunar::diagnosticLog("xcloud-perf", "page=%zu cards=%zu mount_us=%lld",
        cloud_page_.index + 1, cloud_cards_.size(),
        static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(mount).count()));
    requestCloudMetadata();
}

void MainActivity::cancelCloudMetadata() {
    if (cloud_cancel_) cloud_cancel_->store(true);
}

void MainActivity::requestCloudMetadata() {
    // Single flight: a cancelled job's completion picks up only the latest page.
    if (cloud_preview_ || resume_cloud_posters_ || cloud_metadata_busy_ || cloud_cards_.empty() ||
        connecting_->load() || stream_source_ != StreamSource::Cloud || ctrl_->isMockMode() ||
        platform::networkWorkersShuttingDown()) return;
    std::vector<api::CloudTitle> missing;
    const auto now = std::chrono::steady_clock::now();
    for (size_t i = cloud_page_.begin; i < cloud_page_.end; ++i) {
        const auto& title = cloud_model_.items[i];
        if (!api::XboxApiClient::needsCloudMetadata(title)) continue;
        const auto retry = cloud_retry_after_.find(title.product_id);
        if (retry == cloud_retry_after_.end() || retry->second <= now) missing.push_back(title);
    }
    if (missing.empty()) return;

    const auto locale = ctrl_->getPreferredGameLanguage();
    const auto alive = alive_;
    const auto cancel = cloud_cancel_ = std::make_shared<std::atomic<bool>>(false);
    cloud_metadata_busy_ = true;
    // Only one page job runs at a time. Keep a separate curl handle so a
    // healthy connection survives page changes without locking the auth client.
    const bool started = platform::startNetworkWorker("cloud-page",
        [this, alive, cancel, locale, ctrl = ctrl_, http = cloud_catalog_http_,
         page = std::move(missing)]() mutable {
            const auto stopped = [alive, cancel] {
                return !alive->load() || cancel->load() || platform::networkWorkersShuttingDown();
            };
            std::vector<api::CloudTitle> updates;
            const auto started_at = std::chrono::steady_clock::now();
            try {
                if (!http) http = std::make_shared<api::HttpClient>();
                updates = api::XboxApiClient::fetchCloudPageMetadataWithClient(
                    *http, page, locale, stopped);
                if (!updates.empty() && !stopped()) ctrl->rememberCloudPageMetadata(locale, updates);
            } catch (...) {
                lunar::diagnosticLog("ui-main", "cloud page lookup failed");
            }
            if (!alive->load() || platform::networkWorkersShuttingDown()) return;
            const auto elapsed = std::chrono::steady_clock::now() - started_at;
            lunar::diagnosticLog("xcloud-perf", "metadata_ms=%lld requested=%zu updated=%zu cancelled=%d",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()),
                page.size(), updates.size(), cancel->load());
            brls::sync([this, alive, cancel, updates = std::move(updates), http,
                        requested = std::move(page)] {
                if (!alive->load()) return;
                cloud_metadata_busy_ = false;
                cloud_catalog_http_ = http;
                if (cancel->load()) {
                    requestCloudMetadata();
                    return;
                }
                // Patch live cards in place. The next explicit sort, search or
                // tab selection can use new names without reordering under focus.
                for (const auto& update : updates) {
                    cloud_metadata_[update.product_id] = update;
                    for (size_t i = 0; i < cloud_cards_.size(); ++i) {
                        auto& title = cloud_model_.items[cloud_page_.begin + i];
                        if (title.product_id != update.product_id) continue;
                        applyCloudMetadata(title, update);
                        cloud_cards_[i]->updateTitle(title, cloud_poster_batch_);
                    }
                }
                // Avoid a request on every revisit for products that legitimately
                // have no poster or failed to hydrate. Cancellations bypass this.
                const auto retry = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                for (const auto& title : requested) {
                    const auto it = cloud_metadata_.find(title.product_id);
                    if (it == cloud_metadata_.end() || api::XboxApiClient::needsCloudMetadata(it->second))
                        cloud_retry_after_[title.product_id] = retry;
                    else
                        cloud_retry_after_.erase(title.product_id);
                }
            });
        });
    if (!started) cloud_metadata_busy_ = false;
}

void MainActivity::setCloudQuery(std::string query) {
    if (cloud_search_query_.empty() && !query.empty()) {
        before_search_ = cloudAnchorFor(cloud_model_, cloud_page_, cloud_slot_);
    }
    if (!cloud_search_query_.empty() && query.empty()) {
        restore_cloud_focus_ = std::exchange(before_search_, {});
    } else {
        cloud_page_.index = 0;
        cloud_slot_ = 0;
    }
    cloud_first_view_ = false;
    cloud_search_query_ = std::move(query);
    updateCloudSearchButtonLabel();
    rebuildCloudList();
    focusCloudCard();
}

void MainActivity::promptCloudSearch() {
    auto* ime = brls::Application::getImeManager();
    if (!ime || !canBrowseCloud()) return;
    auto alive = alive_;
    if (cloud_preview_) cloud_first_view_ = false;
    ime->openForText(
        [this, alive](std::string text) {
            if (!alive->load() || stream_source_ != StreamSource::Cloud ||
                !canBrowseCloud()) return;
            auto space = [](unsigned char c) { return std::isspace(c); };
            text.erase(text.begin(), std::find_if_not(text.begin(), text.end(), space));
            text.erase(std::find_if_not(text.rbegin(), text.rend(), space).base(), text.end());
            setCloudQuery(std::move(text));
        },
        brls::getStr("lunarnx/main/search_ime_title"),
        brls::getStr("lunarnx/main/search_ime_hint"),
        64,
        cloud_search_query_,
        0);
}

void MainActivity::startCloudTitleStream(const std::string& title_id,
                                         const std::string& title_name) {
    lunar::diagnosticLog("ui-main", "startCloudTitleStream begin id=%s name=%s",
                         title_id.c_str(), title_name.c_str());
    signout_pending_ = false;
    if (!status_) return;
    if (fetching_cloud_->load() && !cloud_preview_) return;
    if (cloud_preview_ && cloud_request_) {
        // Retire the remaining HTTP work before the player touches auth. An
        // early click is bound to the actual launch ID, never a mutable slot.
        if (pending_cloud_launch_ || title_id.empty()) return;
        cloud_first_view_ = false;
        pending_cloud_launch_.emplace();
        pending_cloud_launch_->title_id = title_id;
        pending_cloud_launch_->name = title_name;
        cloud_request_->cancelled = true;
        status_->setText(brls::getStr("lunarnx/main/starting_xcloud", title_name));
        return;
    }
    if (connecting_->exchange(true)) {
        lunar::diagnosticLog("ui-main", "xCloud Play ignored: startup already active");
        return;
    }
    const auto stream_state = ctrl_->getState();
    if (stream_state == app::StreamState::Connecting ||
        stream_state == app::StreamState::Streaming) {
        connecting_->store(false);
        return;
    }

    cancelCloudMetadata();
    resume_cloud_posters_ = true;
    PosterLoader::instance().beginBatch();
    for (auto* card : cloud_cards_) card->releasePoster(true);
    PosterLoader::instance().trim();

    status_->setText(brls::getStr("lunarnx/main/starting_xcloud", title_name));

    StreamLaunchRequest request;
    request.target = StreamLaunchTarget::CloudTitle;
    request.target_id = title_id;
    request.display_name = title_name;
    request.width = stream_width_;
    request.height = stream_height_;
    request.bitrate_kbps = stream_bitrate_kbps_;
    request.options.video_backend = video_backend_;
    request.options.post_process_mode = post_process_mode_;
    request.options.dithering_enabled = dithering_enabled_;

    auto alive = alive_;
    auto connecting = connecting_;
    auto* status = status_;
    auto completion = [alive, connecting, status, title_name](
                          StreamLaunchResult result, const std::string& detail) {
        connecting->store(false);
        if (!alive->load() || !status) return;
        if (result == StreamLaunchResult::Started) {
            status->setText(brls::getStr("lunarnx/main/streaming_title", title_name));
        } else if (result == StreamLaunchResult::Cancelled) {
            status->setText(brls::getStr("lunarnx/main/xcloud_cancelled"));
        } else {
            status->setText(detail.empty()
                ? brls::getStr("lunarnx/main/xcloud_failed", title_name)
                : brls::getStr("lunarnx/main/retry_detail", detail));
        }
    };

    brls::Application::pushActivity(
        new StreamLoadingActivity(ctrl_, std::move(request), std::move(completion)),
        brls::TransitionAnimation::NONE);
}

} // namespace lunar::ui
#endif
