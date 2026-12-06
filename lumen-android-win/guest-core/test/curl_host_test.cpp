// Native check of curl_host.cpp's request shaping (redirects, COPYPOSTFIELDS, USERAGENT, TIMEOUT, Location resolving), no Wine:
//   cd lumen-android-win/guest-core/test && g++ -std=c++17 -I../include -I../../include -I../../../logger/include curl_host_test.cpp -o /tmp/curl_host_test && /tmp/curl_host_test
#include "../src/curl_host.cpp"
#include <cassert>
#include <cstdio>
#include <vector>

void Log::vlog(LogLevel, const char*, const char*, va_list) {}
const LumenHostApi* lumen_api;

struct Seen { std::string method, url, headers, body; int timeout_ms; };
static std::vector<Seen> seen;
static int fake_http(const char* method, const char* url, const char* headers, const void* body, size_t n, int timeout_ms,
                     LumenHttpSink hdr, LumenHttpSink bod, void* user) {
    seen.push_back({method, url, headers, std::string((const char*) body, n), timeout_ms});
    auto line = [&](const char* l) { hdr(user, l, strlen(l)); };
    if (strstr(url, "/start")) {
        line("HTTP/2 302");
        line("location: next?x=1");
        bod(user, "redirect body", 13);
        return 302;
    }
    line("HTTP/1.1 200 OK");
    bod(user, "final", 5);
    return 200;
}
static size_t collect(char* p, size_t s, size_t n, void* u) { ((std::string*) u)->append(p, s * n); return s * n; }

int main() {
    assert(resolve("https://h/a/b?q", "/c") == "https://h/c");
    assert(resolve("https://h/a/b?q", "c") == "https://h/a/c");
    assert(resolve("https://h/a/b", "//g/x") == "https://g/x");
    assert(resolve("https://h", "c") == "https://h/c");
    assert(resolve("https://h/a/b?q", "?z") == "https://h/a/b?z");
    assert(resolve("https://h/a", "http://o/p?u=https://x") == "http://o/p?u=https://x");
    assert(resolve("https://h/a", "/p?u=https://x") == "https://h/p?u=https://x");

    LumenHostApi api{};
    api.size = sizeof api;
    api.http_request = fake_http;
    lumen_api = &api;

    // the mod's shapes: chat_translate (COPYPOSTFIELDS only), server_banner (FOLLOWLOCATION + USERAGENT + TIMEOUT)
    std::string body;
    long code = 0;
    CURL* c = curl_easy_init();
    curl_easy_setopt(c, CURLOPT_URL, "https://h/dir/start");
    curl_easy_setopt(c, CURLOPT_COPYPOSTFIELDS, "q=1");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "lumen/1");
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
    assert(curl_easy_perform(c) == CURLE_OK);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    assert(code == 200 && body == "final");
    assert(seen.size() == 2);
    assert(seen[0].method == "POST" && seen[0].body == "q=1" && seen[0].headers == "User-Agent: lumen/1\r\n" && seen[0].timeout_ms == 8000);
    assert(seen[1].method == "GET" && seen[1].url == "https://h/dir/next?x=1" && seen[1].body.empty()); // 302: POST -> GET

    // no FOLLOWLOCATION: the 302 and its body are the answer; an own User-Agent header wins
    seen.clear();
    body.clear();
    curl_slist* l = curl_slist_append(nullptr, "user-agent: mine");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, l);
    assert(curl_easy_perform(c) == CURLE_OK);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    assert(code == 302 && body == "redirect body" && seen.size() == 1 && seen[0].method == "GET");
    assert(seen[0].headers == "user-agent: mine\r\n");
    curl_slist_free_all(l);
    curl_easy_cleanup(c);
    puts("curl_host_test: ok");
}
