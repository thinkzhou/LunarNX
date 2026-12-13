// Run with xcloud_tls_test.py. The build deliberately disables the legacy
// default so only the production Xbox clients can enable verification.
#include "../src/api/xbox_api_client.h"

using lunar::api::HttpResponse;

static bool success(const HttpResponse& response, const char* method) {
    return !response.network_error && response.status_code == 200 && response.body == method;
}

int main(int argc, char** argv) {
    using namespace lunar::api;
    if (argc != 4) return 2;
    const std::string local = "http://127.0.0.1:" + std::string(argv[1]);
    const std::string trusted = "https://localhost:" + std::string(argv[2]);
    const std::string mismatched = "https://127.0.0.1:" + std::string(argv[2]);
    HttpClient client;
    XboxApiClient xbox(client, {}, {}, {});

    if (!success(client.get(local + "/local"), "GET")) return 1;
    if (!client.get("file:///dev/null").network_error) return 1;
    if (std::string(argv[3]) == "reject") {
        if (!client.get(trusted).network_error || !client.post(trusted, "{}").network_error ||
            !client.del(trusted).network_error) return 1;
        return 0;
    }

    if (!success(client.get(trusted), "GET") ||
        !success(client.post(trusted, "{}"), "POST") ||
        !success(client.del(trusted), "DELETE") ||
        !success(client.getSensitive(trusted + "/redirect", "/redacted"), "GET"))
        return 1;
    if (!client.get(mismatched).network_error) return 1;
    auto downgrade = client.post(trusted + "/downgrade", "fixture");
    if (!downgrade.network_error || downgrade.status_code != 307) return 1;
    if (!success(client.get(trusted + "/recovered"), "GET")) return 1;

    // Verify that switching Xbox on did not mutate another client's policy.
    HttpClient legacy;
    if (!success(legacy.get(mismatched + "/control"), "GET")) return 1;
    return 0;
}
