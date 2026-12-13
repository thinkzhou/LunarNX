#pragma once

#include "../common.h"
#include "http_client.h"
#include <string>
#include <vector>
#include <map>
#include <functional>

namespace lunar::api {

enum class GssvSessionKind {
    Home,
    Cloud,
};

inline const char* gssvSessionKindPath(GssvSessionKind kind) {
    return kind == GssvSessionKind::Cloud ? "cloud" : "home";
}

struct XboxConsole {
    std::string id;
    std::string name;
    std::string console_type;     // "XboxSeriesS", "XboxOne", etc.
    std::string power_state;      // "ConnectedStandby", "On", etc.
    std::string locale;
};

struct CloudTitle {
    std::string title_id;     // used for /play (titleId or XCloudTitleId)
    std::string product_id;   // catalog / store product id
    std::string name;         // ProductTitle or fallback
    std::string image_url;    // poster/tile URL when available
    std::string publisher;
    bool is_recent = false;
};

struct SessionConfig {
    std::string ip_address;
    uint16_t port = 9002;  // Xbox remote play default
    std::string srtp_key;
    std::string ice_exchange_path;
    int keep_alive_seconds = 300;
};

struct KeepAliveResult {
    bool ok = false;
    int status_code = 0;
    bool network_error = false;

    bool isAuthError() const {
        return status_code == 401 || status_code == 403;
    }

    bool isTerminalSessionError() const {
        return status_code == 404 || status_code == 410;
    }
};

struct CreateSessionRequest {
    GssvSessionKind kind = GssvSessionKind::Home;
    std::string server_id;   // home
    std::string title_id;    // cloud
    int width = 1280;
    int height = 720;
    std::string os_name;     // empty = derive from height
    std::string locale = "en-US";
};

class XboxApiClient {
public:
    XboxApiClient(HttpClient& http, const std::string& web_token,
                  const std::string& user_hash, const std::string& gssv_token);

    // Console discovery
    std::vector<XboxConsole> getConsoles(HttpClient::CancelCallback cancel = {});

    // Cloud title catalog (requires cloud base_url + cloud gsToken)
    std::vector<CloudTitle> getRecentCloudTitles(HttpClient::CancelCallback cancel = {});
    std::vector<CloudTitle> getCloudTitles(HttpClient::CancelCallback cancel = {},
                                           bool* complete = nullptr);
    // Invoked on the caller's worker before waiting for optional feeds.
    // The reference is borrowed for the duration of the call only.
    using DirectoryCallback = std::function<void(const std::vector<CloudTitle>&)>;
    // XStreaming-aligned library: /v2/titles + official productIds + catalog hydration.
    // With parallel=true, cancel may run on multiple workers. The caller
    // must supply a thread-safe predicate. No task outlives this call.
    // Only a complete /v2/titles result may replace the persistent library.
    // With require_complete, existing recent_out and new_out are fallback
    // memberships for failed feeds. Only rows in the fresh directory survive.
    // A partial download or MRU fallback is still useful for temporary browsing.
    std::vector<CloudTitle> getHydratedCloudLibrary(
        std::vector<CloudTitle>* recent_out = nullptr,
        std::vector<CloudTitle>* new_out = nullptr,
        HttpClient::CancelCallback cancel = {}, bool* complete = nullptr,
        bool require_complete = false, bool parallel = false,
        DirectoryCallback on_directory = {});
    // product ids from Game Pass "new" sigls feed
    std::vector<std::string> getNewCloudProductIds(HttpClient::CancelCallback cancel = {});

    // Worker-only public catalog lookup. At most one request for 20 missing
    // products. Apply results by product_id, never by display name or position.
    // Does not use session credentials or change the account library.
    // Reuse a dedicated, unauthenticated client across serialized page requests.
    static std::vector<CloudTitle> fetchCloudPageMetadataWithClient(
        HttpClient& http, const std::vector<CloudTitle>& page, const std::string& locale,
        HttpClient::CancelCallback cancel = {}, const std::string& catalog_base_url = {});
    static bool needsCloudMetadata(const CloudTitle& title);
    static std::vector<CloudTitle> fetchCloudPageMetadata(
        const std::vector<CloudTitle>& page, const std::string& locale,
        HttpClient::CancelCallback cancel = {}, const std::string& catalog_base_url = {});

    // Session management
    std::string createSession(const std::string& server_id, int width = 1280, int height = 720,
                              HttpClient::CancelCallback cancel = {});
    std::string createSession(const CreateSessionRequest& request,
                              HttpClient::CancelCallback cancel = {});
    std::string pollSessionState(const std::string& session_id, HttpClient::CancelCallback cancel = {});
    SessionConfig getSessionConfig(const std::string& session_id, HttpClient::CancelCallback cancel = {});

    // Cloud ReadyToConnect → POST /connect with MSAL access token
    bool sendConnect(const std::string& session_id, const std::string& user_token,
                     HttpClient::CancelCallback cancel = {});

    // SDP exchange
    bool sendSdpOffer(const std::string& session_id, const std::string& sdp,
                      HttpClient::CancelCallback cancel = {});
    std::string getSdpAnswer(const std::string& session_id, HttpClient::CancelCallback cancel = {});

    // ICE exchange
    bool sendIceCandidates(const std::string& session_id, const std::string& ice_json,
                           HttpClient::CancelCallback cancel = {});
    std::string getIceCandidates(const std::string& session_id, HttpClient::CancelCallback cancel = {});

    // Session lifecycle
    KeepAliveResult sendKeepAliveDetailed(const std::string& session_id,
                                          HttpClient::CancelCallback cancel = {});
    bool sendKeepAlive(const std::string& session_id, HttpClient::CancelCallback cancel = {});
    bool deleteSession(const std::string& session_id, HttpClient::CancelCallback cancel = {});
    bool cleanupActiveSessions(GssvSessionKind kind,
                               HttpClient::CancelCallback cancel = {});
    void setBaseUrl(const std::string& base_url);
    // When set, catalog.gamepass.com / titles.json calls are rewritten to this base
    // (used by local mock_xbox server). Empty means real Microsoft hosts.
    void setCatalogBaseUrl(const std::string& base_url) { catalog_base_url_ = base_url; }
    void setCatalogLanguage(const std::string& locale) {
        catalog_language_ = locale.empty() ? "en-US" : locale;
    }
    void setSessionKind(GssvSessionKind kind) { session_kind_ = kind; }
    GssvSessionKind getSessionKind() const { return session_kind_; }
    std::string getSessionId() const { return session_id_; }
    std::string getLastError() const { return last_error_; }

    // Update tokens after refresh
    void updateTokens(const std::string& web_token, const std::string& gssv_token) {
        web_token_ = web_token;
        gssv_token_ = gssv_token;
    }

private:
    std::string sessionBasePath() const;
    std::vector<CloudTitle> parseCloudTitleList(const std::string& body, bool* repaired = nullptr,
                                                bool* valid = nullptr);
    HttpResponse requestRecent(HttpClient& http, HttpClient::CancelCallback cancel) const;
    HttpResponse requestNew(HttpClient& http, HttpClient::CancelCallback cancel) const;
    std::vector<CloudTitle> parseRecent(const HttpResponse& resp, bool* valid = nullptr);
    std::vector<std::string> parseNew(const HttpResponse& resp, bool* valid = nullptr);
    std::vector<std::string> loadOfficialProductIds() const;
    std::vector<CloudTitle> hydrateCatalogProducts(
        const std::vector<std::string>& product_ids,
        const std::map<std::string, CloudTitle>& v2_by_product,
        HttpClient::CancelCallback cancel, HttpClient* public_http = nullptr);
    static std::string normalizeProductId(std::string id);

    HttpClient& http_;
    std::string web_token_;
    std::string user_hash_;
    std::string gssv_token_;
    std::string base_url_;
    std::string catalog_base_url_;
    std::string catalog_language_ = "en-US";
    GssvSessionKind session_kind_ = GssvSessionKind::Home;
    std::string session_id_;
    std::string last_error_;
};

} // namespace lunar::api
