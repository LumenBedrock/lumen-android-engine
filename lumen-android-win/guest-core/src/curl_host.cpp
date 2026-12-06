// The libcurl calls of lib_http_client*.cpp and of mods (liblumen.so through host_libs.cpp), carried out by the host's
// http_request (lumen_host_api.h): curl_easy_perform collects method, URL, headers and body, makes one blocking host call
// per hop (FOLLOWLOCATION) and feeds the response to the curl header/write callbacks. Websockets (CURLOPT_CONNECT_ONLY)
// fail at once.
#include <curl/curl.h>
#include <lumen_guest.h>
#include <log.h>
#include <strings.h>
#include <unistd.h>
#include <cstdarg>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {
typedef size_t (*DataFn)(char* ptr, size_t size, size_t nmemb, void* user);
struct Handle {
    std::string url, verb = "GET", custom, agent, copied;
    const curl_slist* headers = nullptr;
    const char* postfields = nullptr;
    curl_off_t postsize = -1, infilesize = -1;
    DataFn write = nullptr, header = nullptr, read = nullptr;
    void *writedata = nullptr, *headerdata = nullptr, *readdata = nullptr;
    long code = 0, timeout = 0;
    bool connect_only = false, write_failed = false, follow = false;
    long status = 0;      // of the response being received
    std::string location; // its Location header
};

bool redirecting(const Handle* h) {
    long s = h->status;
    return h->follow && !h->location.empty() && (s == 301 || s == 302 || s == 303 || s == 307 || s == 308);
}

void on_header(void* user, const char* data, size_t size) {
    auto h = (Handle*) user;
    if (size > 5 && !memcmp(data, "HTTP/", 5)) {
        const char* sp = (const char*) memchr(data, ' ', size);
        h->status = sp ? atol(sp + 1) : 0;
        h->location.clear();
    } else if (size > 9 && !strncasecmp(data, "Location:", 9)) {
        h->location.assign(data + 9, size - 9);
        h->location.erase(0, h->location.find_first_not_of(" \t"));
    }
    if (h->header)
        h->header((char*) data, 1, size, h->headerdata);
}
void on_body(void* user, const char* data, size_t size) {
    auto h = (Handle*) user;
    if (redirecting(h))
        return; // like curl: the body of a redirect it follows is not delivered
    if (!h->write_failed && h->write && h->write((char*) data, 1, size, h->writedata) != size)
        h->write_failed = true; // curl stops here; the host transfer just runs out
}

// a Location value -> absolute URL; shortcut: no "../" folding (curl's URL parser does it), fine for the redirects seen
std::string resolve(const std::string& base, const std::string& loc) {
    size_t s = base.find("://"), p = loc.find("://");
    if (s == std::string::npos || (p != std::string::npos && p > 0 && loc.find_first_of("/?#") > p))
        return loc; // already absolute
    if (!loc.compare(0, 2, "//"))
        return base.substr(0, s + 1) + loc;
    size_t path = base.find_first_of("/?#", s + 3), query = base.find_first_of("?#", s + 3);
    std::string origin = base.substr(0, path);
    if (loc[0] == '/')
        return origin + loc;
    std::string dir = path == std::string::npos || base[path] != '/' ? "/" : base.substr(path, query == std::string::npos ? query : query - path);
    return origin + (loc[0] == '?' ? dir : dir.substr(0, dir.rfind('/') + 1)) + loc;
}
}

CURL* curl_easy_init(void) {
    return new Handle();
}

CURLcode curl_easy_setopt(CURL* curl, CURLoption option, ...) {
    auto h = (Handle*) curl;
    va_list ap;
    va_start(ap, option);
    switch (option) {
    case CURLOPT_URL: { const char* s = va_arg(ap, const char*); h->url = s ? s : ""; break; }
    case CURLOPT_CUSTOMREQUEST: { const char* s = va_arg(ap, const char*); h->custom = s ? s : ""; break; }
    case CURLOPT_USERAGENT: { const char* s = va_arg(ap, const char*); h->agent = s ? s : ""; break; }
    case CURLOPT_HTTPGET: if (va_arg(ap, long)) h->verb = "GET"; break;
    case CURLOPT_POST: if (va_arg(ap, long)) h->verb = "POST"; break;
    case CURLOPT_NOBODY: if (va_arg(ap, long)) h->verb = "HEAD"; break;
    case CURLOPT_UPLOAD: if (va_arg(ap, long)) h->verb = "PUT"; break;
    case CURLOPT_CONNECT_ONLY: h->connect_only = va_arg(ap, long) != 0; break;
    case CURLOPT_FOLLOWLOCATION: h->follow = va_arg(ap, long) != 0; break;
    case CURLOPT_TIMEOUT: h->timeout = va_arg(ap, long); break;
    case CURLOPT_WRITEDATA: h->writedata = va_arg(ap, void*); break;
    case CURLOPT_HEADERDATA: h->headerdata = va_arg(ap, void*); break;
    case CURLOPT_READDATA: h->readdata = va_arg(ap, void*); break;
    case CURLOPT_WRITEFUNCTION: h->write = va_arg(ap, DataFn); break;
    case CURLOPT_HEADERFUNCTION: h->header = va_arg(ap, DataFn); break;
    case CURLOPT_READFUNCTION: h->read = va_arg(ap, DataFn); break;
    // both make the request a POST, like curl
    case CURLOPT_POSTFIELDS: h->postfields = va_arg(ap, const char*); h->verb = "POST"; break; // not copied, like curl
    case CURLOPT_COPYPOSTFIELDS: {
        const char* s = va_arg(ap, const char*);
        h->copied.assign(s ? s : "", s ? (h->postsize >= 0 ? (size_t) h->postsize : strlen(s)) : 0);
        h->postfields = h->copied.c_str();
        h->verb = "POST";
        break;
    }
    case CURLOPT_POSTFIELDSIZE: h->postsize = va_arg(ap, long); break;
    case CURLOPT_POSTFIELDSIZE_LARGE: h->postsize = va_arg(ap, curl_off_t); break;
    case CURLOPT_INFILESIZE_LARGE: h->infilesize = va_arg(ap, curl_off_t); break;
    case CURLOPT_HTTPHEADER: h->headers = va_arg(ap, const curl_slist*); break;
    default: break; // CONNECTTIMEOUT (every caller also sets TIMEOUT, which bounds the connect too), NOSIGNAL, others
    }
    va_end(ap);
    return CURLE_OK;
}

CURLcode curl_easy_perform(CURL* curl) {
    auto h = (Handle*) curl;
    if (h->connect_only) {
        Log::warn("HttpClient", "websockets are not supported in the Windows guest core: %s", h->url.c_str());
        return CURLE_COULDNT_CONNECT;
    }
    // diagnostics: LUMEN_HTTP_STALL=1 stalls every request (the mod's handlers then never run), =<text> only URLs
    // containing it; LUMEN_HTTP_OFFLINE=1 fails the rest like a PC without network
    const char* stall = getenv("LUMEN_HTTP_STALL");
    if (stall && (!strcmp(stall, "1") || h->url.find(stall) != std::string::npos)) {
        Log::info("HttpClient", "stalled: %s %s", h->custom.empty() ? h->verb.c_str() : h->custom.c_str(), h->url.c_str());
        for (;;) sleep(3600);
    }
    if (getenv("LUMEN_HTTP_OFFLINE")) {
        Log::info("HttpClient", "offline: %s", h->url.c_str());
        return CURLE_COULDNT_RESOLVE_HOST;
    }
    if (lumen_api->size < offsetof(LumenHostApi, http_request) + sizeof(lumen_api->http_request)) {
        Log::debug("HttpClient", "host has no HTTP: %s", h->url.c_str());
        return CURLE_COULDNT_CONNECT;
    }
    std::string body;
    if (h->postfields) {
        body.assign(h->postfields, h->postsize >= 0 ? (size_t) h->postsize : strlen(h->postfields));
    } else if (h->read) {
        curl_off_t want = h->verb == "PUT" ? h->infilesize : h->postsize;
        char buf[16384];
        while (want < 0 || (curl_off_t) body.size() < want) {
            size_t r = h->read(buf, 1, sizeof buf, h->readdata);
            if (r == 0)
                break;
            if (r > sizeof buf)
                return CURLE_ABORTED_BY_CALLBACK; // CURL_READFUNC_ABORT or an error
            body.append(buf, r);
        }
    }
    std::string headers;
    bool own_agent = false;
    for (auto l = h->headers; l; l = l->next) { // all of them: the host's libcurl treats Content-Length/Expect like Linux curl
        headers.append(l->data).append("\r\n");
        own_agent |= !strncasecmp(l->data, "User-Agent:", 11);
    }
    // shortcut: sent after the custom headers, where curl puts USERAGENT before Accept; servers do not care about the order
    if (!h->agent.empty() && !own_agent)
        headers += "User-Agent: " + h->agent + "\r\n";
    std::string method = h->custom.empty() ? h->verb : h->custom, url = h->url;
    int timeout_ms = h->timeout > 0 ? (int) h->timeout * 1000 : 0; // shortcut: per hop, curl counts the whole transfer
    int r;
    for (int hops = 0;; hops++) {
        h->status = 0;
        h->location.clear();
        r = lumen_api->http_request(method.c_str(), url.c_str(), headers.c_str(), body.data(), body.size(), timeout_ms, on_header, on_body, h);
        if (r <= 0 || !redirecting(h))
            break;
        if (hops == 30) // libcurl's default CURLOPT_MAXREDIRS
            return CURLE_TOO_MANY_REDIRECTS;
        url = resolve(url, h->location);
        // libcurl without CURLOPT_POSTREDIR: 303 turns anything but HEAD into GET, 301/302 turn POST into GET
        if (r == 303 ? method != "HEAD" : (r == 301 || r == 302) && method == "POST") {
            method = "GET";
            body.clear();
        }
    }
    h->code = r > 0 ? r : 0;
    if (r == LUMEN_HTTP_ERR_RESOLVE)
        return CURLE_COULDNT_RESOLVE_HOST;
    if (r == LUMEN_HTTP_ERR_CONNECT)
        return CURLE_COULDNT_CONNECT;
    if (r < 0)
        return CURLE_RECV_ERROR;
    return h->write_failed ? CURLE_WRITE_ERROR : CURLE_OK;
}

CURLcode curl_easy_getinfo(CURL* curl, CURLINFO info, ...) {
    va_list ap;
    va_start(ap, info);
    if (info == CURLINFO_RESPONSE_CODE)
        *va_arg(ap, long*) = ((Handle*) curl)->code;
    else if (info == CURLINFO_ACTIVESOCKET)
        *va_arg(ap, curl_socket_t*) = -1;
    va_end(ap);
    return CURLE_OK;
}

void curl_easy_cleanup(CURL* curl) {
    delete (Handle*) curl;
}

// the host's HTTP stack (third_party/curl), the same versions as the Linux engine's runtime
const char* curl_version(void) {
    return "libcurl/8.21.0 OpenSSL/3.5.7 nghttp2/1.66.0";
}

struct curl_slist* curl_slist_append(struct curl_slist* list, const char* data) {
    auto item = (curl_slist*) malloc(sizeof(curl_slist));
    item->data = strdup(data);
    item->next = nullptr;
    if (!list)
        return item;
    auto last = list;
    while (last->next)
        last = last->next;
    last->next = item;
    return list;
}

void curl_slist_free_all(struct curl_slist* list) {
    while (list) {
        auto next = list->next;
        free(list->data);
        free(list);
        list = next;
    }
}

CURLcode curl_ws_recv(CURL*, void*, size_t, size_t* recv, const struct curl_ws_frame** meta) {
    if (recv)
        *recv = 0;
    if (meta)
        *meta = nullptr;
    return CURLE_COULDNT_CONNECT;
}

CURLcode curl_ws_send(CURL*, const void*, size_t, size_t* sent, curl_off_t, unsigned int) {
    if (sent)
        *sent = 0;
    return CURLE_COULDNT_CONNECT;
}
