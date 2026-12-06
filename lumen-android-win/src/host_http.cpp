// http_request of lumen_host_api.h on libcurl + OpenSSL + nghttp2 (third_party/curl), the Linux engine's HTTP stack.
// The handle is set up like mcpelauncher-client/src/jni/lib_http_client.cpp sets its own, everything else stays at
// libcurl's defaults as on Linux (HTTP/2 when the server offers it, Accept: */*, curl's Content-Type/Content-Length/Expect
// rules, no redirects, no cookies, no decompression, no timeouts), so requests look the same on the wire.
// Only Windows addition: certificates are checked against the Windows root store.
#include <curl/curl.h>
#include <windows.h>
#include "common.h"
#include "../include/lumen_host_api.h"
#include "http_shape.h"
#include <algorithm>
#include <cstring>
#include <string>

namespace {
struct Call {
    LumenHttpSink on_header, on_body;
    void* user;
    const char* body;
    size_t left, got;
};

size_t on_header(char* p, size_t, size_t n, void* u) {
    auto c = (Call*)u;
    size_t len = n;
    while (len && (p[len - 1] == '\n' || p[len - 1] == '\r')) len--;
    if (len) c->on_header(c->user, p, len); // the API passes lines without their end and no empty lines
    return n;
}
size_t on_body(char* p, size_t, size_t n, void* u) {
    auto c = (Call*)u;
    c->on_body(c->user, p, n);
    c->got += n;
    return n;
}
size_t on_read(char* p, size_t size, size_t n, void* u) {
    auto c = (Call*)u;
    size_t k = std::min(size * n, c->left);
    memcpy(p, c->body, k);
    c->body += k;
    c->left -= k;
    return k;
}
}

GAPI int host_http_request(const char* method, const char* url, const char* headers, const void* body, size_t body_size,
                           int timeout_ms, LumenHttpSink header_sink, LumenHttpSink body_sink, void* user) {
    ULONGLONG t0 = GetTickCount64();
    Call call{header_sink, body_sink, user, (const char*)body, body_size, 0};
    CURL* c = curl_easy_init();
    if (!c) {
        lumen_log("http %s: curl_easy_init failed", method);
        return LUMEN_HTTP_ERR_OTHER;
    }
    curl_slist* list = nullptr;
    for (const char* p = headers; p && *p;) {
        const char* e = strstr(p, "\r\n");
        std::string line = e ? std::string(p, e - p) : std::string(p);
        if (!line.empty()) list = curl_slist_append(list, line.c_str());
        p = e ? e + 2 : p + line.size();
    }
    curl_easy_setopt(c, CURLOPT_URL, url);
    // the request kinds lib_http_client.cpp sets: HTTPGET, NOBODY, UPLOAD (PUT), POST + body, else CUSTOMREQUEST (+ body)
    if (!strcmp(method, "GET")) {
        curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
    } else if (!strcmp(method, "HEAD")) {
        curl_easy_setopt(c, CURLOPT_NOBODY, 1L);
    } else if (!strcmp(method, "PUT")) {
        curl_easy_setopt(c, CURLOPT_UPLOAD, 1L);
        curl_easy_setopt(c, CURLOPT_READFUNCTION, on_read);
        curl_easy_setopt(c, CURLOPT_READDATA, &call);
        curl_easy_setopt(c, CURLOPT_INFILESIZE_LARGE, (curl_off_t)body_size);
    } else {
        bool post = !strcmp(method, "POST");
        if (post)
            curl_easy_setopt(c, CURLOPT_POST, 1L);
        else
            curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
        if (post || body_size) {
            curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body_size);
            curl_easy_setopt(c, CURLOPT_POSTFIELDS, body_size ? (const char*)body : "");
        }
    }
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, &call);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &call);
    curl_easy_setopt(c, CURLOPT_SSL_OPTIONS, (long)CURLSSLOPT_NATIVE_CA); // Linux uses the system CA bundle
    if (timeout_ms > 0) curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, (long)timeout_ms);

    http_shape::Trace shape(c, [](const char* l) { lumen_log("[HttpShape] %s", l); });
    CURLcode r = curl_easy_perform(c);
    shape.finish(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(c);
    curl_slist_free_all(list);

    if (r != CURLE_OK)
        status = r == CURLE_COULDNT_RESOLVE_HOST || r == CURLE_COULDNT_RESOLVE_PROXY ? LUMEN_HTTP_ERR_RESOLVE
                 : r == CURLE_COULDNT_CONNECT                                       ? LUMEN_HTTP_ERR_CONNECT
                                                                                    : LUMEN_HTTP_ERR_OTHER;
    // no query string in the log: it may carry tokens
    lumen_log("http %s %.*s -> %ld%s%s (%zu bytes sent, %zu received, %llu ms)", method, (int)strcspn(url, "?"), url, status,
              r ? " curl error: " : "", r ? curl_easy_strerror(r) : "", body_size, call.got, (unsigned long long)(GetTickCount64() - t0));
    return (int)status;
}
