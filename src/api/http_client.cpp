#include "http_client.h"
#include "../diagnostics.h"
#include <chrono>
#include <curl/curl.h>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>

namespace lunar::api {

#ifndef LUNARNX_CURL_FORCE_MBEDTLS
#define LUNARNX_CURL_FORCE_MBEDTLS 1
#endif

#ifndef LUNARNX_CURL_VERIFY_SSL
#define LUNARNX_CURL_VERIFY_SSL 1
#endif

#ifndef LUNARNX_CURL_PROVIDER
#define LUNARNX_CURL_PROVIDER "unknown"
#endif

#ifndef LUNARNX_CURL_VERBOSE
#define LUNARNX_CURL_VERBOSE 0
#endif

#ifndef LUNARNX_CURL_TIMEOUT_MS
#define LUNARNX_CURL_TIMEOUT_MS 30000
#endif

namespace {
std::once_flag curl_init_once;

#if defined(__SWITCH__) && LUNARNX_CURL_VERBOSE
static int curl_debug_callback(CURL*, curl_infotype type, char* data, size_t size, void*) {
    if (type != CURLINFO_TEXT || data == nullptr || size == 0) {
        return 0;
    }

    std::string line(data, size);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.pop_back();
    }
    if (!line.empty()) {
        lunar::diagnosticLog("http-curl", "%s", line.c_str());
    }
    return 0;
}
#endif

static const char* curl_error_text(CURLcode res, char* error_buffer) {
    if (error_buffer && error_buffer[0] != '\0') {
        return error_buffer;
    }
    return curl_easy_strerror(res);
}

static curl_slist* append_header(curl_slist* hlist, const std::string& key,
                                 const std::string& value) {
    std::string line = value.empty() ? key + ":" : key + ": " + value;
    curl_slist* next = curl_slist_append(hlist, line.c_str());
    return next ? next : hlist;
}

static curl_slist* build_header_list(std::map<std::string, std::string> headers) {
    if (headers.find("Accept") == headers.end()) {
        headers["Accept"] = "*/*";
    }
    if (headers.find("Expect") == headers.end()) {
        headers["Expect"] = "";
    }

    curl_slist* hlist = nullptr;
    for (const auto& [key, value] : headers) {
        hlist = append_header(hlist, key, value);
    }
    return hlist;
}

static void log_curl_result(CURL* curl, const char* method, const std::string& url,
                            CURLcode res, const char* error_text) {
    long status = 0;
    long os_errno = 0;
    long ssl_verify = 0;
    long primary_port = 0;
    char* primary_ip = nullptr;
    double namelookup = 0.0;
    double connect = 0.0;
    double appconnect = 0.0;
    double starttransfer = 0.0;
    double total = 0.0;
    curl_off_t downloaded = 0;

    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(curl, CURLINFO_OS_ERRNO, &os_errno);
    curl_easy_getinfo(curl, CURLINFO_SSL_VERIFYRESULT, &ssl_verify);
    curl_easy_getinfo(curl, CURLINFO_PRIMARY_IP, &primary_ip);
    curl_easy_getinfo(curl, CURLINFO_PRIMARY_PORT, &primary_port);
    curl_easy_getinfo(curl, CURLINFO_NAMELOOKUP_TIME, &namelookup);
    curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME, &connect);
    curl_easy_getinfo(curl, CURLINFO_APPCONNECT_TIME, &appconnect);
    curl_easy_getinfo(curl, CURLINFO_STARTTRANSFER_TIME, &starttransfer);
    curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME, &total);
    curl_easy_getinfo(curl, CURLINFO_SIZE_DOWNLOAD_T, &downloaded);

    lunar::diagnosticLog(
        "http",
        "%s %s result=%d status=%ld errno=%ld ssl_verify=%ld ip=%s port=%ld "
        "time_dns=%.3f time_connect=%.3f time_tls=%.3f time_first_byte=%.3f time_total=%.3f downloaded=%.0f error=%s",
        method,
        url.c_str(),
        static_cast<int>(res),
        status,
        os_errno,
        ssl_verify,
        primary_ip ? primary_ip : "",
        primary_port,
        namelookup,
        connect,
        appconnect,
        starttransfer,
        total,
        static_cast<double>(downloaded),
        res == CURLE_OK ? "" : error_text);
}
}

struct ResponseSink {
    std::string& body;
    size_t limit;
};

static size_t write_callback(void* contents, size_t size, size_t nmemb, void* userp) {
    auto& sink = *static_cast<ResponseSink*>(userp);
    // Check before appending, including chunked and decompressed responses.
    // Returning a short count aborts the transfer with CURLE_WRITE_ERROR.
    if (size && nmemb > (sink.limit - sink.body.size()) / size) return 0;
    const size_t total = size * nmemb;
    sink.body.append(static_cast<const char*>(contents), total);
    return total;
}

static size_t header_callback(void* contents, size_t size, size_t nmemb, void* userp) {
    auto* headers = static_cast<std::map<std::string, std::string>*>(userp);
    size_t total = size * nmemb;
    std::string line(static_cast<const char*>(contents), total);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
        line.pop_back();
    auto colon = line.find(':');
    if (colon != std::string::npos) {
        std::string key = line.substr(0, colon);
        std::string value = line.substr(colon + 1);
        if (!value.empty() && value.front() == ' ')
            value.erase(0, 1);
        (*headers)[key] = value;
    }
    return total;
}

static int progress_callback(void* userp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* cancel = static_cast<HttpClient::CancelCallback*>(userp);
    return (cancel && *cancel && (*cancel)()) ? 1 : 0;
}

static bool lockUnlessCancelled(std::unique_lock<std::timed_mutex>& lock,
                                const HttpClient::CancelCallback& cancel) {
    if (!cancel) {
        lock.lock();
        return true;
    }
    if (cancel()) return false;

    constexpr auto kCancelPollInterval = std::chrono::milliseconds(10);
    while (!lock.try_lock_for(kCancelPollInterval)) {
        if (cancel()) return false;
    }
    return !cancel();
}

static HttpResponse cancelledResponse(const char* method,
                                      const std::string& diagnostic_url) {
    HttpResponse response;
    response.network_error = true;
    response.error_message = "cancelled";
    lunar::diagnosticLog("http", "%s %s cancelled before transfer",
                         method, diagnostic_url.c_str());
    return response;
}

static void apply_common_options(CURL* curl, const std::string& url, struct curl_slist* hlist,
                                 ResponseSink* body, std::map<std::string, std::string>* headers,
                                 HttpClient::CancelCallback* cancel, char* error_buffer, long timeout_ms) {
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error_buffer);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_callback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, headers);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hlist);
    constexpr long timeout_seconds = (LUNARNX_CURL_TIMEOUT_MS + 999L) / 1000L;
    constexpr long connect_timeout_seconds = timeout_seconds < 10L ? timeout_seconds : 10L;
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(LUNARNX_CURL_TIMEOUT_MS));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_seconds);
    if (timeout_ms > 0 && (LUNARNX_CURL_TIMEOUT_MS <= 0 || timeout_ms < LUNARNX_CURL_TIMEOUT_MS))
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, connect_timeout_seconds * 1000L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, connect_timeout_seconds);
    // Abort if the transfer stalls (common on /v2/titles at ~1MB under bad routes).
    // This lets callers fall back to recent titles instead of waiting the full timeout.
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);   // <1 KiB/s
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 20L);      // for 20 seconds
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 50L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 60L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_COOKIEFILE, "");
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "LunarNX");
#if defined(__SWITCH__)
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 16384L);
#endif
#if defined(__SWITCH__) && LUNARNX_CURL_VERBOSE
    curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);
    curl_easy_setopt(curl, CURLOPT_DEBUGFUNCTION, curl_debug_callback);
#endif
    if (cancel && *cancel) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_callback);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancel);
    }
}

#ifdef LUNARNX_XBOX_CA_BUNDLE
// RomFS is read-only. Share one immutable buffer across all easy handles.
// CAINFO_BLOB works even if mbedTLS was built without filesystem support.
static const std::string& xbox_ca_bundle() {
    static const std::string pem = []() -> std::string {
        std::unique_ptr<FILE, int (*)(FILE*)> file(
            std::fopen(LUNARNX_XBOX_CA_BUNDLE, "rb"), &std::fclose);
        if (!file || std::fseek(file.get(), 0, SEEK_END) != 0) return {};
        const long length = std::ftell(file.get());
        if (length <= 0 || length > 512 * 1024 || std::fseek(file.get(), 0, SEEK_SET) != 0)
            return {};
        std::string data(static_cast<size_t>(length), '\0');
        if (std::fread(data.data(), 1, data.size(), file.get()) != data.size()) return {};
        return data;
    }();
    return pem;
}
#endif

// Reapply after every curl_easy_reset and never start a transfer if a security
// option failed. Explicit HTTP endpoints remain usable for local servers.
static CURLcode perform_request(CURL* curl, const std::string& url, bool xbox_tls) {
    const bool verify = xbox_tls || LUNARNX_CURL_VERIFY_SSL;
    CURLcode rc = curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, verify ? 1L : 0L);
    if (rc != CURLE_OK) return rc;
    rc = curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, verify ? 2L : 0L);
    if (rc != CURLE_OK) return rc;
    if (!xbox_tls) return curl_easy_perform(curl);

    const bool https = curl_strnequal(url.c_str(), "https://", 8);
    if (!https && !curl_strnequal(url.c_str(), "http://", 7))
        return CURLE_UNSUPPORTED_PROTOCOL;
// A devkitPro build may pick up the newer bundled headers before those
// belonging to its older system libcurl. Use its supported numeric options.
#if LIBCURL_VERSION_NUM >= 0x075500 && (!defined(__SWITCH__) || LUNARNX_CURL_FORCE_MBEDTLS)
    const char* protocol = https ? "https" : "http";
    rc = curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, protocol);
    if (rc != CURLE_OK) return rc;
    rc = curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, protocol);
#else
    const long protocol = https ? CURLPROTO_HTTPS : CURLPROTO_HTTP;
    rc = curl_easy_setopt(curl, CURLOPT_PROTOCOLS, protocol);
    if (rc != CURLE_OK) return rc;
    rc = curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, protocol);
#endif
    if (rc != CURLE_OK) return rc;
#ifdef LUNARNX_XBOX_CA_BUNDLE
    if (https) {
        const auto& pem = xbox_ca_bundle();
        if (pem.empty()) return CURLE_SSL_CACERT_BADFILE;
        curl_blob roots{const_cast<char*>(pem.data()), pem.size(), CURL_BLOB_NOCOPY};
        rc = curl_easy_setopt(curl, CURLOPT_CAPATH, nullptr);
        if (rc != CURLE_OK) return rc;
        rc = curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &roots);
        if (rc != CURLE_OK) return rc;
    }
#endif
    return curl_easy_perform(curl);
}

HttpClient::HttpClient() {
    std::call_once(curl_init_once, []() {
#if LUNARNX_CURL_FORCE_MBEDTLS && LIBCURL_VERSION_NUM >= 0x075600
        curl_global_sslset(CURLSSLBACKEND_MBEDTLS, nullptr, nullptr);
#endif
        curl_global_init(CURL_GLOBAL_DEFAULT);
        lunar::diagnosticLog("http",
                             "curl init: %s provider=%s force_mbedtls=%d default_verify_ssl=%d verbose=%d timeout_ms=%d",
                             curl_version(), LUNARNX_CURL_PROVIDER,
                             LUNARNX_CURL_FORCE_MBEDTLS, LUNARNX_CURL_VERIFY_SSL,
                             LUNARNX_CURL_VERBOSE, LUNARNX_CURL_TIMEOUT_MS);
    });
    curl_handle_ = curl_easy_init();
}

HttpClient::~HttpClient() {
    if (curl_handle_) {
        curl_easy_cleanup(static_cast<CURL*>(curl_handle_));
        curl_handle_ = nullptr;
    }
}

HttpResponse HttpClient::get(const std::string& url,
                              const std::map<std::string, std::string>& headers,
                              CancelCallback cancel) {
    return getImpl(url, url, headers, std::move(cancel));
}

HttpResponse HttpClient::getSensitive(
    const std::string& url, const std::string& diagnostic_url,
    const std::map<std::string, std::string>& headers, CancelCallback cancel) {
    return getImpl(url, diagnostic_url, headers, std::move(cancel));
}

HttpResponse HttpClient::getImpl(const std::string& url,
                                  const std::string& diagnostic_url,
                                  const std::map<std::string, std::string>& headers,
                                  CancelCallback cancel) {
    std::unique_lock<std::timed_mutex> lock(mutex_, std::defer_lock);
    if (!lockUnlessCancelled(lock, cancel)) {
        return cancelledResponse("GET", diagnostic_url);
    }
    HttpResponse response;
    body_buf_.clear();
    resp_headers_.clear();
    char error_buffer[CURL_ERROR_SIZE] = {};

    auto merged = default_headers_;
    for (const auto& [k, v] : headers) merged[k] = v;
    struct curl_slist* hlist = build_header_list(std::move(merged));

    CURL* curl = static_cast<CURL*>(curl_handle_);
    if (!curl) {
        response.network_error = true;
        response.error_message = "curl init failed";
        lunar::diagnosticLog("http", "GET %s failed: %s",
                             diagnostic_url.c_str(), response.error_message.c_str());
        curl_slist_free_all(hlist);
        return response;
    }
    curl_easy_reset(curl);
    lunar::diagnosticLog("http", "GET %s begin", diagnostic_url.c_str());
    ResponseSink sink{body_buf_, response_limit_};
    apply_common_options(curl, url, hlist, &sink, &resp_headers_, &cancel, error_buffer, timeout_ms_);

    CURLcode res = perform_request(curl, url, xbox_tls_);
    const char* error_text = curl_error_text(res, error_buffer);
    log_curl_result(curl, "GET", diagnostic_url, res, error_text);
    curl_slist_free_all(hlist);
    // Always capture HTTP status when the peer started responding, even on timeout.
    {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        if (status > 0) response.status_code = static_cast<int>(status);
    }
    if (res != CURLE_OK) {
        response.network_error = true;
        response.error_message = error_text;
        fprintf(stderr, "[http] GET %s failed: %s\n", diagnostic_url.c_str(), error_text);
        lunar::diagnosticLog("http", "GET %s failed: %s body_len=%zu status=%d",
                             diagnostic_url.c_str(), response.error_message.c_str(),
                             body_buf_.size(), response.status_code);
    }
    response.body = std::move(body_buf_);
    response.headers = std::move(resp_headers_);
    return response;
}

HttpResponse HttpClient::post(const std::string& url,
                               const std::string& body,
                               const std::map<std::string, std::string>& headers,
                               CancelCallback cancel) {
    std::unique_lock<std::timed_mutex> lock(mutex_, std::defer_lock);
    if (!lockUnlessCancelled(lock, cancel)) {
        return cancelledResponse("POST", url);
    }
    HttpResponse response;
    body_buf_.clear();
    resp_headers_.clear();
    char error_buffer[CURL_ERROR_SIZE] = {};

    auto merged = default_headers_;
    for (const auto& [k, v] : headers) merged[k] = v;
    struct curl_slist* hlist = build_header_list(std::move(merged));

    CURL* curl = static_cast<CURL*>(curl_handle_);
    if (!curl) {
        response.network_error = true;
        response.error_message = "curl init failed";
        lunar::diagnosticLog("http", "POST %s failed: %s",
                             url.c_str(), response.error_message.c_str());
        curl_slist_free_all(hlist);
        return response;
    }
    curl_easy_reset(curl);
    lunar::diagnosticLog("http", "POST %s begin body_len=%zu", url.c_str(), body.size());
    ResponseSink sink{body_buf_, response_limit_};
    apply_common_options(curl, url, hlist, &sink, &resp_headers_, &cancel, error_buffer, timeout_ms_);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));

    CURLcode res = perform_request(curl, url, xbox_tls_);
    const char* error_text = curl_error_text(res, error_buffer);
    log_curl_result(curl, "POST", url, res, error_text);
    curl_slist_free_all(hlist);
    // Always capture HTTP status when the peer started responding, even on timeout.
    {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        if (status > 0) response.status_code = static_cast<int>(status);
    }
    if (res != CURLE_OK) {
        response.network_error = true;
        response.error_message = error_text;
        fprintf(stderr, "[http] POST %s failed: %s\n", url.c_str(), error_text);
        lunar::diagnosticLog("http", "POST %s failed: %s body_len=%zu status=%d",
                             url.c_str(), response.error_message.c_str(),
                             body_buf_.size(), response.status_code);
    }
    response.body = std::move(body_buf_);
    response.headers = std::move(resp_headers_);
    return response;
}

HttpResponse HttpClient::del(const std::string& url,
                              const std::map<std::string, std::string>& headers,
                              CancelCallback cancel) {
    std::unique_lock<std::timed_mutex> lock(mutex_, std::defer_lock);
    if (!lockUnlessCancelled(lock, cancel)) {
        return cancelledResponse("DELETE", url);
    }
    HttpResponse response;
    body_buf_.clear();
    resp_headers_.clear();
    char error_buffer[CURL_ERROR_SIZE] = {};

    auto merged = default_headers_;
    for (const auto& [k, v] : headers) merged[k] = v;
    struct curl_slist* hlist = build_header_list(std::move(merged));

    CURL* curl = static_cast<CURL*>(curl_handle_);
    if (!curl) {
        response.network_error = true;
        response.error_message = "curl init failed";
        lunar::diagnosticLog("http", "DELETE %s failed: %s",
                             url.c_str(), response.error_message.c_str());
        curl_slist_free_all(hlist);
        return response;
    }
    curl_easy_reset(curl);
    lunar::diagnosticLog("http", "DELETE %s begin", url.c_str());
    ResponseSink sink{body_buf_, response_limit_};
    apply_common_options(curl, url, hlist, &sink, &resp_headers_, &cancel, error_buffer, timeout_ms_);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "DELETE");

    CURLcode res = perform_request(curl, url, xbox_tls_);
    const char* error_text = curl_error_text(res, error_buffer);
    log_curl_result(curl, "DELETE", url, res, error_text);
    curl_slist_free_all(hlist);
    // Always capture HTTP status when the peer started responding, even on timeout.
    {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        if (status > 0) response.status_code = static_cast<int>(status);
    }
    if (res != CURLE_OK) {
        response.network_error = true;
        response.error_message = error_text;
        fprintf(stderr, "[http] DELETE %s failed: %s\n", url.c_str(), error_text);
        lunar::diagnosticLog("http", "DELETE %s failed: %s body_len=%zu status=%d",
                             url.c_str(), response.error_message.c_str(),
                             body_buf_.size(), response.status_code);
    }
    response.body = std::move(body_buf_);
    response.headers = std::move(resp_headers_);
    return response;
}

void HttpClient::setDefaultHeader(const std::string& key, const std::string& value) {
    default_headers_[key] = value;
}

} // namespace lunar::api
