#pragma once
#ifdef __SWITCH__
#include <borealis.hpp>
#include "../app/stream_controller.h"
#include "poster_loader.h"
#include "cloud_library_model.h"
#include <memory>
#include <optional>
#include <atomic>
#include <chrono>
#include <map>
#include <string>
#include <vector>

namespace lunar::ui {

class CloudGameCard;

class MainActivity : public brls::Activity {
public:
    MainActivity(std::shared_ptr<app::StreamController> ctrl);
    ~MainActivity();
    brls::View* createContentView() override;
    void onPause() override;
    void onResume() override;

private:
    std::shared_ptr<app::StreamController> ctrl_;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::shared_ptr<std::atomic<bool>> connecting_ = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> fetching_consoles_ = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> fetching_cloud_ = std::make_shared<std::atomic<bool>>(false);
    brls::Label* gamer_tag_ = nullptr;
    brls::Box* workspace_ = nullptr;
    std::vector<brls::View*> cloud_frame_views_;
    brls::Label* cloud_count_ = nullptr;
    brls::ScrollingFrame* scroll_frame_ = nullptr;
    brls::Box* content_root_ = nullptr;
    brls::Box* content_header_ = nullptr;
    brls::Box* console_list_ = nullptr;
    brls::Label* status_ = nullptr;
    brls::Button* source_xbox_ = nullptr;
    brls::Button* source_cloud_ = nullptr;
    brls::Button* refresh_btn_ = nullptr;
    brls::Button* cloud_search_btn_ = nullptr;
    brls::Box* cloud_toolbar_ = nullptr;
    brls::Button* cloud_all_tab_ = nullptr;
    brls::Button* cloud_recent_tab_ = nullptr;
    brls::Button* cloud_new_tab_ = nullptr;
    brls::Button* cloud_sort_btn_ = nullptr;
    brls::Button* cloud_prev_ = nullptr;
    brls::Button* cloud_next_ = nullptr;
    brls::Label* cloud_page_label_ = nullptr;
    brls::Label* content_title_ = nullptr;
    brls::Label* content_subtitle_ = nullptr;
    enum class StreamSource { Xbox, Cloud };
    StreamSource stream_source_ = StreamSource::Xbox;
    std::string cloud_search_query_;
    CloudLibraryFilter cloud_filter_ = CloudLibraryFilter::Recent;
    CloudLibrarySort cloud_sort_ = CloudLibrarySort::RecentFirst;
    CloudLibraryViewModel cloud_model_;
    CloudLibraryPage cloud_page_;
    size_t cloud_slot_ = 0;
    std::optional<CloudLibraryAnchor> before_search_;
    std::optional<CloudLibraryAnchor> restore_cloud_focus_;
    // A preview is local to this screen. Only the final snapshot enters the controller.
    bool cloud_preview_ = false;
    std::vector<api::CloudTitle> preview_items_;
    struct CloudRequest {
        std::string locale;
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        std::atomic<bool> cancelled{false};
        std::atomic<bool> finished{false};
        // Set only on the worker, consumed on the UI thread after completion.
        bool ok = false;
        bool cache_hit = false;
        bool restored_cache = false;
        std::string error;
    };
    std::shared_ptr<CloudRequest> cloud_request_;
    std::optional<api::CloudTitle> pending_cloud_launch_;
    bool paused_ = false;
    bool cloud_finish_deferred_ = false;
    bool cloud_first_view_ = true;
    bool resume_cloud_posters_ = false;
    PosterLoader::BatchId cloud_poster_batch_ = 0;
    std::vector<CloudGameCard*> cloud_cards_;
    std::map<std::string, api::CloudTitle> cloud_metadata_;
    std::map<std::string, std::chrono::steady_clock::time_point> cloud_retry_after_;
    std::shared_ptr<api::HttpClient> cloud_catalog_http_;
    std::shared_ptr<std::atomic<bool>> cloud_cancel_;
    bool cloud_metadata_busy_ = false;

    int stream_width_ = 1280;
    int stream_height_ = 720;
    int stream_bitrate_kbps_ = 10000;
    std::string preferred_game_language_ = "auto";
    stream::VideoBackend video_backend_ = stream::VideoBackend::HardwareZeroCopy;
    stream::PostProcessMode post_process_mode_ = stream::PostProcessMode::Off;
    bool dithering_enabled_ = false;
    bool vibration_enabled_ = true;
    int rumble_strength_percent_ = 50;
    std::chrono::steady_clock::time_point signout_press_time_{};
    std::atomic<bool> signout_pending_{false};
    std::atomic<bool> signout_running_{false};
    std::atomic<bool> mock_auto_connect_attempted_{false};

    void startConsoleStream(const std::string& server_id, const std::string& console_name);
    void startCloudTitleStream(const std::string& title_id, const std::string& title_name);
    void installStateCallback();
    void installCloudFrameViews(brls::AppletFrame* frame);
    void refreshConsoles();
    bool canBrowseCloud() const;
    void clearCloudPreview();
    void showCloudPreview(const std::shared_ptr<CloudRequest>& request, CloudLibraryViewModel& model);
    void finishCloudFetch(const std::shared_ptr<CloudRequest>& request);
    void rebuildCloudList();
    void prepareConsoleListForReplacement(brls::View* preferred_focus = nullptr);
    void setConsoleListMessage(const std::string& message);
    void setListLoading(const std::string& title, const std::string& detail);
    void setFetchControlsEnabled(bool enabled);
    void setStreamSource(StreamSource source);
    void highlightStreamSource();
    void updateRefreshButtonLabel();
    void promptCloudSearch();
    void updateCloudSearchButtonLabel();
    void selectCloudTab(CloudLibraryFilter filter);
    void stepCloudTab(int direction);
    void cycleCloudSort();
    void changeCloudPage(int direction);
    void renderCloudPage();
    void focusCloudCard();
    void setCloudQuery(std::string query);
    void updateCloudToolbar();
    void requestCloudMetadata();
    void cancelCloudMetadata();
    std::vector<brls::View*> cloudToolbarControls() const;
    void confirmSignOut();
    void resetToAuthActivity();
    void refreshCurrentSource(bool prefer_cache = false);
    void openStreamSettings();
};

} // namespace lunar::ui
#endif
