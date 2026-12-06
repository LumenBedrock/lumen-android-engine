// mcpelauncher_host_dlopen/_dlsym/_dlclose for mods (minecraft_utils.cpp getApi): the host libraries a Linux mod reaches
// that way (liblumen.so: libSDL3.so.0, libcurl.so.4, libpulse-simple.so.0) come from the host API or from guest code here.
// Every other name gets NULL, so the mod switches that feature off (it may dlclose() a handle with the guest linker, so
// unknown names must never get a fake handle).
#include <lumen_guest.h>
#include <curl/curl.h>
#include <log.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <vector>

#define HOST_HAS(f) (lumen_api->size >= offsetof(LumenHostApi, f) + sizeof(lumen_api->f))

// ---- libpulse-simple.so.0: playback only, one host audio stream per pa_simple (no pa_simple_read: no recording) ----
namespace {
struct PaSampleSpec { int32_t format; uint32_t rate; uint8_t channels; };
enum { PA_STREAM_PLAYBACK = 1, PA_SAMPLE_S16LE = 3, PA_ERR_CONNECTIONREFUSED = 6, PA_ERR_NOTSUPPORTED = 19 };
struct PaSimple {
    void* host = nullptr;
    std::mutex m;
    std::condition_variable played;
    std::vector<char> buf; // written, buf[pos..] not played yet
    size_t pos = 0, bytes_per_s = 0;
    unsigned long long written = 0, fed = 0;
};

// host audio thread: hands out what was written, silence after it
void pa_feed(void* user, void* data, int bytes) {
    auto s = (PaSimple*) user;
    std::lock_guard<std::mutex> l(s->m);
    size_t n = std::min((size_t) bytes, s->buf.size() - s->pos);
    memcpy(data, s->buf.data() + s->pos, n);
    memset((char*) data + n, 0, bytes - n);
    s->pos += n;
    s->fed += n;
    if (s->pos == s->buf.size()) {
        s->buf.clear();
        s->pos = 0;
        s->played.notify_all();
    }
}

void* pa_new(const char*, const char* name, int dir, const char*, const char* stream, const PaSampleSpec* ss, const void*,
             const void*, int* error) {
    int err = !HOST_HAS(audio_close) ? PA_ERR_CONNECTIONREFUSED
              : dir != PA_STREAM_PLAYBACK || !ss || ss->format != PA_SAMPLE_S16LE || !ss->rate || !ss->channels ? PA_ERR_NOTSUPPORTED
                                                                                                                  : 0;
    PaSimple* s = nullptr;
    if (!err) {
        s = new PaSimple;
        s->bytes_per_s = (size_t) ss->rate * ss->channels * 2;
        s->host = lumen_api->audio_open(ss->rate, ss->channels, LUMEN_AUDIO_S16, pa_feed, s);
        if (s->host) {
            lumen_api->audio_set_paused(s->host, 0);
        } else {
            delete s;
            s = nullptr;
            err = PA_ERR_CONNECTIONREFUSED;
        }
    }
    if (error)
        *error = err;
    Log::info("PulseSimple", "pa_simple_new(%s, %s, dir %d, %u Hz, %d ch) -> %p (error %d)", name ? name : "", stream ? stream : "", dir,
              ss ? ss->rate : 0, ss ? ss->channels : 0, (void*) s, err);
    return s;
}

// shortcut: buffers everything instead of blocking while the device is full; the mod writes one short sound per stream
int pa_write(PaSimple* s, const void* data, size_t bytes, int* error) {
    std::lock_guard<std::mutex> l(s->m);
    s->buf.insert(s->buf.end(), (const char*) data, (const char*) data + bytes);
    s->written += bytes;
    if (error)
        *error = 0;
    return 0;
}

// plays out what was written first (the mod frees right after its write, on its own thread)
void pa_free(PaSimple* s) {
    if (!s)
        return;
    {
        std::unique_lock<std::mutex> l(s->m);
        auto left = std::chrono::milliseconds(1000 * (s->buf.size() - s->pos) / s->bytes_per_s + 2000);
        s->played.wait_for(l, left, [s] { return s->buf.empty(); });
    }
    lumen_api->audio_close(s->host); // returns after a running pa_feed
    Log::info("PulseSimple", "pa_simple_free(%p): %llu bytes written, %llu played", (void*) s, s->written, s->fed);
    delete s;
}

struct Sym { const char* name; void* fn; };
const Sym kCurl[] = {
    {"curl_easy_init", (void*) curl_easy_init}, {"curl_easy_setopt", (void*) curl_easy_setopt},
    {"curl_easy_perform", (void*) curl_easy_perform}, {"curl_easy_getinfo", (void*) curl_easy_getinfo},
    {"curl_easy_cleanup", (void*) curl_easy_cleanup}, {"curl_slist_append", (void*) curl_slist_append},
    {"curl_slist_free_all", (void*) curl_slist_free_all}, {"curl_version", (void*) curl_version},
};
const Sym kPulse[] = {{"pa_simple_new", (void*) pa_new}, {"pa_simple_write", (void*) pa_write}, {"pa_simple_free", (void*) pa_free}};

template <size_t N> void* find(const Sym (&t)[N], const char* name) {
    for (auto& e : t)
        if (!strcmp(e.name, name))
            return e.fn;
    return nullptr;
}

char kSdl, kCurlLib, kPulseLib; // fake handles: only compared, never dereferenced
}

void* lumen_host_dlopen(const char* name, int) {
    void* h = !name                                                                            ? nullptr
              : !strcmp(name, "libcurl.so.4")                                                  ? &kCurlLib // "already loaded" for RTLD_NOLOAD too
              : !strcmp(name, "libSDL3.so.0") && HOST_HAS(sdl_get_proc_address)               ? &kSdl
              : !strcmp(name, "libpulse-simple.so.0") && HOST_HAS(audio_close)                 ? &kPulseLib
                                                                                               : nullptr;
    Log::info("HostLibs", "host dlopen(%s) -> %s", name ? name : "(null)", h ? "served" : "NULL");
    return h;
}

void* lumen_host_dlsym(void* handle, const char* name) {
    void* r = !name                   ? nullptr
              : handle == &kSdl       ? lumen_api->sdl_get_proc_address(name)
              : handle == &kCurlLib   ? find(kCurl, name)
              : handle == &kPulseLib  ? find(kPulse, name)
                                      : nullptr;
    if (!r)
        Log::info("HostLibs", "host dlsym(%p, %s) -> NULL", handle, name ? name : "(null)");
    return r;
}

int lumen_host_dlclose(void*) {
    return 0;
}
