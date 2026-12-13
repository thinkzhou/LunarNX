#!/usr/bin/env python3
import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def require(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")


def read(path: str) -> str:
    file_path = ROOT / path
    require(file_path.exists(), f"missing {path}")
    return file_path.read_text()


def method_body(source: str, signature: str, next_signature: str) -> str:
    start = source.find(signature)
    require(start >= 0, f"missing method: {signature}")
    end = source.find(next_signature, start)
    require(end > start, f"missing method boundary after: {signature}")
    return source[start:end]


def main() -> None:
    loading_header = read("src/ui/stream_loading_activity.h")
    loading_source = read("src/ui/stream_loading_activity.cpp")
    main_header = read("src/ui/main_activity.h")
    main_source = read("src/ui/main_activity.cpp")
    cloud_model = read("src/ui/cloud_library_model.cpp")
    cloud_card = read("src/ui/cloud_game_card.cpp")
    grid_navigation = read("src/ui/grid_navigation.h")
    controller_header = read("src/app/stream_controller.h")
    controller_source = read("src/app/stream_controller.cpp")
    api_source = read("src/api/xbox_api_client.cpp")
    poster_header = read("src/ui/poster_loader.h")
    poster_source = read("src/ui/poster_loader.cpp")

    require("acknowledgeFailure" in loading_header + loading_source,
            "stream startup failures must wait for explicit acknowledgement")
    require("failure_pending_" in loading_header and
            "error_card_" in loading_header,
            "the loading activity must retain a visible failure card")
    failure_body = method_body(
        loading_source,
        "void StreamLoadingActivity::handleConnectionResult",
        "void StreamLoadingActivity::showFailure")
    require("finish(StreamLaunchResult::Failed" not in failure_body and
            "returnToMain();" not in failure_body,
            "a failed connection must not immediately return to MainActivity")
    require("ControllerButton::BUTTON_X" in loading_source and
            "ControllerButton::BUTTON_Y" in loading_source,
            "common controller buttons must acknowledge the failure prompt")

    require("setListLoading" in main_header + main_source and
            "ProgressSpinner" in main_source,
            "Xbox and xCloud fetches must show an inline loading card")
    require("setFetchControlsEnabled" in main_header + main_source and
            "ButtonState::DISABLED" in main_source,
            "fetch controls must be disabled while a request is running")
    require("used_cached_fallback" in main_source,
            "live refresh fallback must be reported as cached data")
    require("restoreCloudTitlesFromCache" in controller_header + controller_source,
            "the controller must expose a cache-only cloud library restore")
    cloud_source_body = method_body(
        main_source,
        "void MainActivity::setStreamSource",
        "void MainActivity::highlightStreamSource")
    fetch = method_body(main_source, "void MainActivity::refreshCurrentSource(",
                        "void MainActivity::startConsoleStream(")
    require("refreshCurrentSource(true)" in cloud_source_body and
            "hasCloudTitles()" in cloud_source_body and
            "restoreCloudTitlesFromCache" not in cloud_source_body and
            0 <= fetch.find("startNetworkWorker(") <
            fetch.find("prefer_cache && ctrl->restoreCloudTitlesFromCache()") <
            fetch.find("cache_hit || ctrl->fetchCloudTitles(true, on_directory, cancelled)"),
            "entering xCloud must try SD on a worker and skip the network on hit")
    require("if (complete && !mock_mode_.load()) saveCloudLibraryCache()" in controller_source
            and "cloud_cache::belongsTo" in controller_source and
            "std::remove(cloud_path.c_str())" in controller_source,
            "only complete account-owned libraries may persist across sessions")
    require("fetchCloudPageMetadataWithClient" in main_source and
            "cloud_catalog_http_ = http;" in main_source and
            "cloud_retry_after_" in main_source,
            "reuse a dedicated page client and back off after missing metadata")
    require("fetchCloudTitles(true, on_directory, cancelled)" in main_source,
            "Refresh Library must remain an explicit live refresh")

    require("&complete, have_full_library, !mock_mode_.load()" in controller_source and
            "ctrl->rememberCloudPageMetadata(locale, updates)" in main_source and
            "restoreCloudMetadata(expected_locale)" in controller_source and
            "restoreCloudMetadata(locale)" in controller_source and
            "cloud_cache::clearMetadata(" in controller_source,
            "enable concurrent feeds and account-scoped page persistence on device")

    preview = method_body(main_source, "void MainActivity::showCloudPreview(",
                          "void MainActivity::finishCloudFetch(")
    require("request->finished.load()" in preview and "cloud_request_ != request" in preview and
            "paused_" in preview and "ctrl_->getPreferredGameLanguage() != request->locale" in preview,
            "never mount a stale, covered or wrong-language preview")
    require(0 <= api_source.find("if (full && !require_complete && on_directory)") <
            api_source.find("on_directory(v2_titles)") < api_source.find("parseRecent(mru_started"),
            "deliver an intact directory before waiting for optional requests")
    require("cloud_preview_ || resume_cloud_posters_" in main_source and
            "resolveCloudAnchor(cloud_model_" in main_source and
            "before_search_ = cloudAnchorFor(" in main_source and
            "pending_cloud_launch_" in main_source and "cloud_request_->cancelled = true" in main_source,
            "avoid duplicate page queries, preserve focus and retire catalog work before early play")
    recent_index = api_source.find("parseRecent(mru_started ? recent_feed.take()")
    new_index = api_source.find("parseNew(new_started ? new_feed.take()")
    hydrate_index = api_source.find("hydrateCatalogProducts(hydrate_ids")
    require(0 <= recent_index < hydrate_index and 0 <= new_index < hydrate_index,
            "recent and new title IDs must be known before catalog hydration")
    require("kMaxCatalogHydrate = 80" in api_source,
            "one catalog request should cover recent, new, and first-screen titles")
    model_header = read("src/ui/cloud_library_model.h")
    require("kCloudColumns = 6" in model_header and
            "kCloudPageSize = kCloudColumns * 2" in model_header and
            "start += kCloudColumns" in main_source,
            "the cloud library must fit a complete two-row page")
    require("new CloudGameCard" in main_source and
            "PosterLoader::instance().load" in cloud_card,
            "cloud cards must own bounded poster loading")
    require("new brls::TapGestureRecognizer(this)" in cloud_card and
            "registerClickAction" in cloud_card and
            '"lunarnx/common/play"' in cloud_card,
            "touch and A must use the same cloud card action")
    require('"lunarnx/main/clear_cloud_search"' in main_source and
            "workspace_->updateActionHint(brls::ControllerButton::BUTTON_B" in main_source,
            "B must describe clearing the active search")
    for language in ("en-US", "zh-Hans", "zh-Hant"):
        labels = json.loads(read(f"romfs/i18n/{language}/lunarnx.json"))["main"]
        require(labels["clear_cloud_search"].strip() and
                "L/R" in labels["cloud_navigation_hint"] and
                "ZL/ZR" in labels["cloud_navigation_hint"] and
                "123" in labels["cloud_count"].format(123) and
                "123" in labels["cloud_preview_count"].format(123) and
                labels["cloud_enriching"] and labels["cloud_enriching_detail"],
                f"missing cloud navigation or count in {language}")
    require('setImageFromRes("img/platform/xbox.png")' in cloud_card,
            "cloud cards must retain an Xbox placeholder when cover loading fails")
    require("image_->setWidth(132)" in cloud_card and
            "image_->setHeight(198)" in cloud_card and
            "ImageScalingType::FIT" in cloud_card,
            "portrait store covers must be shown at their full 2:3 aspect ratio")
    require('setImageFromRes("img/platform/xbox.png");\n    image_->setFreeTexture(true)' not in cloud_card,
            "a card must not claim ownership of the shared Xbox placeholder texture")
    textures = read("src/ui/poster_texture_cache.h")
    require("image->setImageFromMem" not in poster_source and
            0 <= textures.find("nvgCreateImageRGBA") < textures.find("nvgDeleteImage") and
            0 <= textures.find("removeCache(old)") < textures.find("view->innerSetImage(handle)") <
            textures.find("view->setFreeTexture(false)") and
            "std::array<Slot, 24>" in textures and "!slot.bindings" in textures and
            "card->releasePoster()" in main_source and "card->releasePoster(true)" in main_source,
            "the pool must own its handles and release placeholder and card references")
    require("CloudLibraryFilter::Recent" in cloud_model and
            "CloudLibrarySort::RecentFirst" in cloud_model,
            "cloud filtering and sorting must remain in the testable model")
    for tab in ("cloud_all_tab_", "cloud_recent_tab_", "cloud_new_tab_"):
        require(tab in main_header + main_source,
                f"cloud category must be a directly focusable tab: {tab}")
    require("cloud_filter_ = CloudLibraryFilter::Recent" in main_header and
            main_source.find("add_cloud_tab(cloud_recent_tab_") <
            main_source.find("add_cloud_tab(cloud_new_tab_") <
            main_source.find("add_cloud_tab(cloud_all_tab_"),
            "cloud tabs must default to Recently played and order Recent, New, All")
    require("stepCloudTab(-1)" in main_source and
            "stepCloudTab(1)" in main_source,
            "L/R must switch directly between cloud category tabs")
    rebuild_body = method_body(
        main_source,
        "void MainActivity::rebuildCloudList()",
        "void MainActivity::cancelCloudMetadata")
    safe_replace_body = method_body(
        main_source,
        "void MainActivity::prepareConsoleListForReplacement(",
        "void MainActivity::confirmSignOut")
    require("prepareConsoleListForReplacement(selected_tab)" in rebuild_body and
            "console_list_->isChildFocused()" in safe_replace_body and
            "giveFocus(stable_focus)" in safe_replace_body,
            "rebuilding a cloud tab must hand focus off before deleting cards")
    require("giveFocus(cloud_search_btn_)" not in rebuild_body,
            "tab changes must not force focus back to Search")
    for button in ("BUTTON_Y", "BUTTON_LB", "BUTTON_RB", "BUTTON_LT", "BUTTON_RT", "BUTTON_X"):
        require(button in main_source,
                f"cloud library controller shortcut missing: {button}")
    for english_hint in ('"Back"', '"Search"', '"Previous tab"',
                         '"Next tab"', '"More / Refresh"'):
        require(english_hint not in main_source,
                f"bottom action hint must not be hard-coded in English: {english_hint}")
    require(main_source.count("}, true, false);") >= 4,
            "secondary cloud shortcuts must remain functional without crowding the hint bar")

    require("posterThumbnailUrl" in poster_source and
            "store-images.s-microsoft.com" in poster_source,
            "Microsoft Store covers must use a bounded thumbnail URL")
    for parameter in ("w=240", "h=360", "q=80", "format=jpg"):
        require(parameter in poster_source,
                f"poster thumbnail URL is missing {parameter}")
    require(poster_source.find("posterThumbnailUrl") <
            poster_source.find("client->get("),
            "poster URL must be resized before the HTTP request")
    require("kPosterMemoryCacheLimit = 8 * 1024 * 1024" in poster_source and
            "findCachedPosterLocked" in poster_source and
            "cachePosterLocked" in poster_source,
            "poster loading must reuse a bounded in-memory cache")
    require("g_queue.size() >= 32" not in poster_source,
            "loading more than 32 games must not discard leading poster jobs")
    require("void runQueueWorker()" in poster_source and
            "for (;;)" in poster_source and "kWorkers = 2" in poster_source and
            "finishAndContinue" not in poster_source,
            "bounded workers must drain a poster batch without racing detached thread teardown")
    require(poster_source.count('startNetworkWorker("poster-load"') == 1,
            "poster loading must not create one detached worker per cover")
    require("kMaximumPosterBytes = 1024 * 1024" in poster_source,
            "resized covers may use up to one MiB without accepting full-size images")
    require("kPosterDiskCacheLimit = 128 * 1024 * 1024" in poster_source and
            "readDiskPoster" in poster_source and
            "writeDiskPoster" in poster_source and
            'temporary = path + ".tmp"' in poster_source,
            "poster loading must use a bounded, atomic SD-card cache")
    page = method_body(main_source, "void MainActivity::changeCloudPage(",
                       "void MainActivity::focusCloudCard()")
    require("renderCloudPage();" in page and "hasPrevious()" in page and
            "hasNext()" in page and "refreshCurrentSource" not in page and
            "getCloudTitles" not in page and "buildCloudLibraryViewModel" not in page,
            "paging must only window the stable results and clamp both edges")
    require("setContentOffsetY(0, false)" in main_source and
            "CloudPageSentinel" not in main_source and
            "changeCloudPage(-1)" in main_source and "changeCloudPage(1)" in main_source,
            "page boundaries must use explicit controls, never hidden focus targets")
    require("wireVerticalGridNavigation" in grid_navigation and
            "setCustomNavigationRoute" in grid_navigation and
            "wireVerticalGridNavigation(rows)" in main_source and
            "rows.back().push_back(card)" in main_source,
            "all mounted cards must participate in focus routing")
    require("fetchCloudPageMetadata" in main_source and
            "cloud_metadata_busy_" in main_source and
            "cancelCloudMetadata();" in safe_replace_body and
            "cloud_cards_[i]->updateTitle" in main_source,
            "missing page metadata must be coalesced, cancellable and applied in place")
    require("{&titles, &recent, &newly}" in rebuild_body,
            "late launch IDs must be applied consistently to every category")
    require("FORTNITE" not in main_source, "do not inject test titles into the library")
    require('brls::getStr("lunarnx/main/cloud_grid_hint")' not in main_source and
            '"lunarnx/main/sort_by"' in main_source,
            "the grid must avoid duplicate controller hints and distinguish sorting from tabs")
    require("makeSectionHeader(" not in rebuild_body,
            "the selected cloud tab must not be repeated as a section heading")

    require("using BatchId = uint32_t" in poster_header and
            "beginBatch" in poster_header,
            "poster loading must expose a generation-scoped batch API")
    begin_batch_body = method_body(
        poster_source,
        "PosterLoader::BatchId PosterLoader::beginBatch()",
        "void PosterLoader::load")
    require("g_queue" in begin_batch_body and
            "unlockViews" in begin_batch_body and "g_active" in begin_batch_body,
            "starting a new poster batch must unlock and cancel queued views")
    load_body = method_body(
        poster_source,
        "void PosterLoader::load",
        "void PosterLoader::clear")
    require(0 <= load_body.find("!isBatchCurrent(batch)") < load_body.find("g_textures.acquire(key)") <
            load_body.find("batch != g_batch") < load_body.find("g_queue.push_back") <
            load_body.rfind("view->ptrLock()") < load_body.find("startQueueWorker()") and
            "if (subscribe(job)) return" in load_body,
            "bind cached and coalesced posters only to current, protected views")
    require(0 <= poster_source.find("decodePoster(*body)") <
            poster_source.find("runOnUiAndWait([ready, job]") and
            "poster.rgba && isBatchCurrent(job->batch)" in poster_source,
            "only worker-decoded pixels from the current batch may reach the GPU")
    require("poster_batch" in main_source and
            "PosterLoader::BatchId poster_batch" in cloud_card,
            "cloud cards must retain the originating poster batch")

    main_destructor = method_body(
        main_source,
        "MainActivity::~MainActivity()",
        "brls::View* MainActivity::createContentView")
    require("PosterLoader::instance().beginBatch()" in main_destructor,
            "destroying MainActivity must invalidate queued poster callbacks")

    for signature, next_signature in (
        ("void MainActivity::refreshConsoles()",
         "void MainActivity::setConsoleListMessage"),
        ("void MainActivity::setConsoleListMessage",
         "void MainActivity::setListLoading"),
        ("void MainActivity::setListLoading",
         "void MainActivity::setFetchControlsEnabled"),
        ("void MainActivity::rebuildCloudList()",
         "void MainActivity::cancelCloudMetadata"),
    ):
        body = method_body(main_source, signature, next_signature)
        require(body.find("PosterLoader::instance().beginBatch()") <
                body.find("prepareConsoleListForReplacement("),
                f"{signature} must invalidate poster jobs before clearing views")
    require("console_list_->clearViews()" in safe_replace_body and
            "cloud_cards_.clear()" in safe_replace_body,
            "centralized list replacement must clear views and stale navigation pointers")

    print("xCloud library UX tests passed")


if __name__ == "__main__":
    main()
