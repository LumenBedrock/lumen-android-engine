#pragma once
// Just enough of libcurl's API for the unchanged mcpelauncher-client/src/jni/lib_http_client*.cpp, carried out by
// the host's http_request (lumen_host_api.h; implementation: src/curl_host.cpp). No websockets.
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void CURL;
typedef int64_t curl_off_t;
typedef int curl_socket_t;

typedef enum {
    CURLE_OK = 0,
    CURLE_COULDNT_RESOLVE_PROXY = 5,
    CURLE_COULDNT_RESOLVE_HOST = 6,
    CURLE_COULDNT_CONNECT = 7,
    CURLE_WRITE_ERROR = 23,
    CURLE_ABORTED_BY_CALLBACK = 42,
    CURLE_TOO_MANY_REDIRECTS = 47,
    CURLE_RECV_ERROR = 56,
    CURLE_AGAIN = 81
} CURLcode;

// libcurl's own numbers: mods built against the real curl.h (liblumen.so) call these functions too (guest-core/src/host_libs.cpp)
typedef enum {
    CURLOPT_TIMEOUT = 13, CURLOPT_NOBODY = 44, CURLOPT_UPLOAD = 46, CURLOPT_POST = 47, CURLOPT_FOLLOWLOCATION = 52,
    CURLOPT_POSTFIELDSIZE = 60, CURLOPT_CONNECTTIMEOUT = 78, CURLOPT_HTTPGET = 80, CURLOPT_CONNECT_ONLY = 141,
    CURLOPT_WRITEDATA = 10001, CURLOPT_URL = 10002, CURLOPT_READDATA = 10009, CURLOPT_POSTFIELDS = 10015,
    CURLOPT_USERAGENT = 10018, CURLOPT_HTTPHEADER = 10023, CURLOPT_HEADERDATA = 10029, CURLOPT_CUSTOMREQUEST = 10036,
    CURLOPT_COPYPOSTFIELDS = 10165, CURLOPT_WRITEFUNCTION = 20011, CURLOPT_READFUNCTION = 20012,
    CURLOPT_HEADERFUNCTION = 20079, CURLOPT_INFILESIZE_LARGE = 30115, CURLOPT_POSTFIELDSIZE_LARGE = 30120
} CURLoption;

typedef enum { CURLINFO_RESPONSE_CODE = 0x200002, CURLINFO_ACTIVESOCKET = 0x50002c } CURLINFO;

struct curl_slist {
    char* data;
    struct curl_slist* next;
};

struct curl_ws_frame {
    int age;
    int flags;
    curl_off_t offset;
    curl_off_t bytesleft;
    size_t len;
};

#define LIBCURL_VERSION_NUM 0x080b00
#define CURLWS_TEXT (1 << 0)
#define CURLWS_BINARY (1 << 1)
#define CURLWS_CONT (1 << 2)
#define CURLWS_CLOSE (1 << 3)
#define CURLWS_PING (1 << 4)
#define CURLWS_PONG (1 << 6)
#define CURL_READFUNC_ABORT 0x10000000
#define CURL_WRITEFUNC_ERROR 0xFFFFFFFF

CURL* curl_easy_init(void);
CURLcode curl_easy_setopt(CURL* curl, CURLoption option, ...);
CURLcode curl_easy_perform(CURL* curl);
CURLcode curl_easy_getinfo(CURL* curl, CURLINFO info, ...);
void curl_easy_cleanup(CURL* curl);
struct curl_slist* curl_slist_append(struct curl_slist* list, const char* data);
void curl_slist_free_all(struct curl_slist* list);
const char* curl_version(void);
CURLcode curl_ws_recv(CURL* curl, void* buffer, size_t buflen, size_t* recv, const struct curl_ws_frame** meta);
CURLcode curl_ws_send(CURL* curl, const void* buffer, size_t buflen, size_t* sent, curl_off_t fragsize, unsigned int flags);

#ifdef __cplusplus
}
#endif
