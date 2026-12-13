#pragma once

#include <string>
#include <map>
#include <functional>
#include <mutex>

namespace lunar::api {

struct HttpResponse {
    int status_code = 0;
    bool network_error = false;
    std::string error_message;
    std::string body;
    std::map<std::string, std::string> headers;
};

class HttpClient {
public:
    using CancelCallback = std::function<bool()>;

    HttpClient();
    ~HttpClient();

    HttpResponse get(const std::string& url, const std::map<std::string, std::string>& headers = {},
                     CancelCallback cancel = {});
    HttpResponse getSensitive(const std::string& url, const std::string& diagnostic_url,
                              const std::map<std::string, std::string>& headers = {},
                              CancelCallback cancel = {});
    HttpResponse post(const std::string& url, const std::string& body,
                      const std::map<std::string, std::string>& headers = {},
                      CancelCallback cancel = {});
    HttpResponse del(const std::string& url, const std::map<std::string, std::string>& headers = {},
                     CancelCallback cancel = {});

    void setDefaultHeader(const std::string& key, const std::string& value);
    // Keep Xbox verification independent of other clients' build defaults.
    void requireXboxTls() {
        std::lock_guard<std::timed_mutex> lock(mutex_);
        xbox_tls_ = true;
    }
    // Optional deadline per transfer on a dedicated handle. A zero
    // value uses the normal build timeout. Cannot extend the build timeout.
    void setTransferTimeoutMs(long limit) {
        std::lock_guard<std::timed_mutex> lock(mutex_);
        timeout_ms_ = limit;
    }
    // Per-client cap on the decoded response body. Default is unlimited.
    void setResponseLimitBytes(std::size_t bytes) {
        std::lock_guard<std::timed_mutex> lock(mutex_);
        response_limit_ = bytes;
    }

private:
    std::map<std::string, std::string> default_headers_;
    void* curl_handle_ = nullptr;
    std::string body_buf_;
    long timeout_ms_ = 0;
    bool xbox_tls_ = false;
    std::size_t response_limit_ = std::string::npos;
    std::map<std::string, std::string> resp_headers_;
    std::timed_mutex mutex_;

    HttpResponse getImpl(const std::string& url, const std::string& diagnostic_url,
                         const std::map<std::string, std::string>& headers,
                         CancelCallback cancel);
};

} // namespace lunar::api
