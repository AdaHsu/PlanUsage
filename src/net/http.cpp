#include "http.h"
#include <WiFiClientSecure.h>
#include <HTTPClient.h>

namespace {

// Sends one request over whichever client the URL scheme called for.
Http::Response exchange(WiFiClient& client, const String& url, const String& body,
                        bool isPost, const Http::Header* headers, size_t headerCount,
                        uint32_t timeoutMs, const char* userAgent) {
    Http::Response res;
    client.setTimeout(timeoutMs / 1000);

    HTTPClient http;
    http.setConnectTimeout(8000);
    http.setTimeout(timeoutMs);
    http.setReuse(false);
    if (userAgent) http.setUserAgent(userAgent);

    if (!http.begin(client, url)) return res;
    for (size_t i = 0; i < headerCount; i++) {
        http.addHeader(headers[i].name, headers[i].value);
    }

    int code = isPost ? http.POST(body) : http.GET();
    res.status = code;
    if (code > 0) res.body = http.getString();
    http.end();
    return res;
}

// Certificate validation is intentionally skipped: maintaining a root CA
// bundle on the device is not worth it for a read-only usage widget on a
// trusted LAN. The credentials it carries are the real secret, not the pipe.
Http::Response run(const String& url, const String& body, bool isPost,
                   const Http::Header* headers, size_t headerCount,
                   uint32_t timeoutMs, const char* userAgent) {
    if (url.startsWith("http://")) {
        WiFiClient plain;
        return exchange(plain, url, body, isPost, headers, headerCount, timeoutMs, userAgent);
    }
    WiFiClientSecure secure;
    secure.setInsecure();
    return exchange(secure, url, body, isPost, headers, headerCount, timeoutMs, userAgent);
}

}  // namespace

Http::Response Http::get(const String& url, const Header* headers,
                         size_t headerCount, uint32_t timeoutMs, const char* userAgent) {
    return run(url, String(), false, headers, headerCount, timeoutMs, userAgent);
}

Http::Response Http::post(const String& url, const String& body,
                          const Header* headers, size_t headerCount,
                          uint32_t timeoutMs) {
    return run(url, body, true, headers, headerCount, timeoutMs, nullptr);
}
