// The host side of lumen_host_api.h: linker extras, hooks, the SDL3 game window (game-window's own
// SDL3 backend, GLES through ANGLE) and GL entry points, all as SysV functions for the guest core.
#include <atomic>
#include "common.h"
#include "../include/lumen_host_api.h"
#include <cstdarg>
#include <cstring>
#include <memory>
#include <vector>
#include <game_window_manager.h>
#include <game_window.h>
#include <log.h>
#include <mcpelauncher/linker.h>
#include <SDL3/SDL.h>

void* gl_get_proc_address(const char* name);
void gl_log_usage(const char* when);

// logger lib's backend for host-side engine code (game-window, hook.cpp)
void Log::vlog(LogLevel level, const char* tag, const char* text, va_list args) {
    char buf[2048];
    vsnprintf(buf, sizeof buf, text, args);
    lumen_log("[%s] %s", tag, buf);
    (void)level;
}

static SymbolMap to_map(size_t n, const LumenSymbol* s) {
    SymbolMap m;
    for (size_t i = 0; i < n; i++) m[s[i].name] = s[i].value;
    return m;
}

static GAPI void h_log(int level, const char* tag, const char* msg) {
    static const char* n[] = {"?", "?", "V", "D", "I", "W", "E", "F"};
    lumen_log("%s [%s] %s", level >= 0 && level <= 7 ? n[level] : "?", tag ? tag : "", msg ? msg : "");
}
static GAPI void* h_load_library(const char* name, size_t n, const LumenSymbol* s) {
    SymbolMap m = to_map(n, s);
    void* h = linker::load_library(name, m);
    lumen_log("fake lib %s: %zu symbols from the guest core", name, n);
    return h;
}
static GAPI void h_relocate(void* h, size_t n, const LumenSymbol* s) { SymbolMap m = to_map(n, s); linker::relocate(h, m); }
static GAPI int h_unload_library(void* h) { return linker::unload_library(h); }
static GAPI int h_dlclose_unlocked(void* h) { return linker::dlclose_unlocked(h); }
static GAPI size_t h_get_library_base(void* h) { return h ? linker::get_library_base(h) : 0; }
static GAPI void h_get_code_region(void* h, size_t* b, size_t* s) { linker::get_library_code_region(h, *b, *s); }

extern "C" void* lumen_hook_create(void*, const char*, void*, void**);
extern "C" void lumen_hook_delete(void*);
extern "C" void lumen_hook_add_library(void*);
extern "C" void lumen_hook_remove_library(void*);
extern "C" void lumen_hook_apply();
static GAPI void* h_hook_create(void* lib, const char* sym, void* repl, void** orig) { lumen_log("hook %s -> %p", sym, repl); return lumen_hook_create(lib, sym, repl, orig); }
static GAPI void h_hook_delete(void* hk) { lumen_hook_delete(hk); }
static GAPI void h_hook_add_library(void* lib) { lumen_hook_add_library(lib); }
static GAPI void h_hook_remove_library(void* lib) { lumen_hook_remove_library(lib); }
static GAPI void h_hook_apply() { lumen_hook_apply(); }

// ---- window ----
static std::shared_ptr<GameWindow> g_win;
static std::string g_dump_dir;
static const bool g_diag = getenv("LUMEN_DIAG") != nullptr; // extra GL/window diagnostics
static LumenEventCallback g_cb;
static void* g_cb_user;
static void emit(LumenEvent e) { if (g_cb) g_cb(g_cb_user, &e); }

static GAPI int h_window_create(const char* title, int w, int h, LumenEventCallback cb, void* user) {
    g_cb = cb;
    g_cb_user = user;
    g_win = GameWindowManager::getManager()->createWindow(title, w, h, GraphicsApi::OPENGL_ES2);
    if (!g_win) { lumen_log("LAST: window creation failed"); return 0; }
    lumen_log("window created %dx%d (SDL3 + ANGLE GLES)", w, h);
    g_win->setDrawCallback([] { emit({LUMEN_EV_DRAW}); });
    g_win->setWindowSizeCallback([](int w, int h) {
        static int lw, lh; // the SDL3 backend repeats the size on every poll: log changes only
        if (w != lw || h != lh) lumen_log("window size %dx%d", lw = w, lh = h);
        LumenEvent e{LUMEN_EV_WINDOW_SIZE}; e.i0 = w; e.i1 = h; emit(e); });
    g_win->setMouseButtonCallback([](double x, double y, int b, MouseButtonAction a) {
        LumenEvent e{LUMEN_EV_MOUSE_BUTTON}; e.d0 = x; e.d1 = y; e.i0 = b; e.i1 = a == MouseButtonAction::RELEASE; emit(e); });
    g_win->setMousePositionCallback([](double x, double y) { LumenEvent e{LUMEN_EV_MOUSE_POSITION}; e.d0 = x; e.d1 = y; emit(e); });
    g_win->setMouseRelativePositionCallback([](double x, double y) { LumenEvent e{LUMEN_EV_MOUSE_RELATIVE}; e.d0 = x; e.d1 = y; emit(e); });
    g_win->setMouseScrollCallback([](double x, double y, double dx, double dy) {
        LumenEvent e{LUMEN_EV_MOUSE_SCROLL}; e.d0 = x; e.d1 = y; e.d2 = dx; e.d3 = dy; emit(e); });
    g_win->setTouchStartCallback([](int id, double x, double y) { LumenEvent e{LUMEN_EV_TOUCH_START}; e.i0 = id; e.d0 = x; e.d1 = y; emit(e); });
    g_win->setTouchUpdateCallback([](int id, double x, double y) { LumenEvent e{LUMEN_EV_TOUCH_UPDATE}; e.i0 = id; e.d0 = x; e.d1 = y; emit(e); });
    g_win->setTouchEndCallback([](int id, double x, double y) { LumenEvent e{LUMEN_EV_TOUCH_END}; e.i0 = id; e.d0 = x; e.d1 = y; emit(e); });
    g_win->setKeyboardCallback([](KeyCode k, KeyAction a, int mods) {
        LumenEvent e{LUMEN_EV_KEYBOARD}; e.i0 = (int)k; e.i1 = a == KeyAction::PRESS ? 0 : a == KeyAction::REPEAT ? 1 : 2; e.i2 = mods; emit(e); });
    g_win->setKeyboardTextCallback([](std::string const& t) { LumenEvent e{LUMEN_EV_KEYBOARD_TEXT}; e.text = t.c_str(); emit(e); });
    g_win->setDropCallback([](std::string const& t) { LumenEvent e{LUMEN_EV_DROP}; e.text = t.c_str(); emit(e); });
    g_win->setPasteCallback([](std::string const& t) { LumenEvent e{LUMEN_EV_PASTE}; e.text = t.c_str(); emit(e); });
    g_win->setGamepadStateCallback([](int id, bool c) { LumenEvent e{LUMEN_EV_GAMEPAD_STATE}; e.i0 = id; e.i1 = c; emit(e); });
    g_win->setGamepadButtonCallback([](int id, GamepadButtonId b, bool p) { LumenEvent e{LUMEN_EV_GAMEPAD_BUTTON}; e.i0 = id; e.i1 = (int)b; e.i2 = p; emit(e); });
    g_win->setGamepadAxisCallback([](int id, GamepadAxisId a, float v) { LumenEvent e{LUMEN_EV_GAMEPAD_AXIS}; e.i0 = id; e.i1 = (int)a; e.f0 = v; emit(e); });
    g_win->setCloseCallback([] { emit({LUMEN_EV_CLOSE}); });
    auto getString = (const char* (*)(unsigned))GameWindowManager::getManager()->getProcAddrFunc()("glGetString");
    if (getString) lumen_log("host GLES context: %s / %s", getString(0x1F01), getString(0x1F02));
    return 1;
}
extern "C" __declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);
extern "C" __declspec(dllimport) void* __stdcall GetModuleHandleA(const char*);
static void* egl_fn(const char* n) { return GetProcAddress(GetModuleHandleA("libEGL.dll"), n); }
static GAPI void h_make_current(int c) {
    if (!g_win) return;
    g_win->makeCurrent(c);
    static int logged;
    if (g_diag && logged++ < 6) {
        auto cur = (void* (*)())egl_fn("eglGetCurrentContext");
        auto err = (int (*)())egl_fn("eglGetError");
        lumen_log("window_make_current(%d): EGL context now %p, eglGetError 0x%x", c, cur ? cur() : nullptr, err ? err() : -1);
    }
}
static GAPI void h_show() { if (g_win) g_win->show(); }
static GAPI void h_close() { if (g_win) g_win->close(); }
static GAPI void h_poll() {
    static long n;
    if (g_diag && (++n == 1 || n == 100 || n % 5000 == 0)) lumen_log("window_poll_events call #%ld", n);
    if (g_win) g_win->pollEvents();
}
static GAPI void h_set_cursor_disabled(int d) { if (g_win) g_win->setCursorDisabled(d); }
static GAPI int h_get_cursor_disabled() { return g_win && g_win->getCursorDisabled(); }
static GAPI int h_get_fullscreen() { return g_win && g_win->getFullscreen(); }
static GAPI void h_set_fullscreen(int f) { if (g_win) g_win->setFullscreen(f); }
static GAPI void h_get_size(int* w, int* h) { if (g_win) g_win->getWindowSize(*w, *h); else *w = *h = 0; }
static GAPI void h_set_clipboard(const char* t) { if (g_win) g_win->setClipboardText(t); }
// Frame pacing for "short stutters" reports: every 10 s one line with the average fps, the longest frame and how many
// frames took over 3x the average (spikes). SDL's performance counter, no allocation, render thread only.
static void pacing_tick() {
    static uint64_t freq, last, windowStart;
    static double maxMs, sumMs;
    static long n, spikes;
    const uint64_t now = SDL_GetPerformanceCounter();
    if (!freq) { freq = SDL_GetPerformanceFrequency(); last = windowStart = now; return; }
    const double ms = (now - last) * 1000.0 / freq;
    last = now;
    if (n > 30 && ms > 3.0 * (sumMs / n) && ms > 8.0) spikes++;
    if (ms > maxMs) maxMs = ms;
    sumMs += ms;
    n++;
    if (now - windowStart >= freq * 10) {
        lumen_log("pacing: %.0f fps avg, longest frame %.1f ms, %ld spikes (> 3x avg) in %ld frames", n * 1000.0 / sumMs, maxMs, spikes, n);
        windowStart = now;
        maxMs = sumMs = 0;
        n = spikes = 0;
    }
}
// Stall sampler for "lag spikes while walking" (test 23: 1-1.7 s frames in world): a watcher thread samples the render
// thread once per stall when a frame runs over 300 ms (at most 40 samples a session), so the log says where it hangs
// (ANGLE shader compile, the game, liblumen...). Costs the render thread one atomic store per frame.
void lumen_stall_watch_start(std::atomic<uint64_t>* lastSwap); // win_runtime.cpp
static std::atomic<uint64_t> g_lastSwap{0}; // SDL's performance counter (QueryPerformanceCounter on Windows)
static GAPI void h_swap() {
    static long frames;
    ++frames;
    pacing_tick();
    g_lastSwap.store(SDL_GetPerformanceCounter(), std::memory_order_relaxed);
    if (frames == 1) lumen_stall_watch_start(&g_lastSwap);
    if (frames == 1) {
        auto cur = (void* (*)())egl_fn("eglGetCurrentContext");
        auto glerr = (unsigned (*)())gl_get_proc_address("glGetError");
        lumen_log("first frame presented (eglSwapBuffers from the game), context %p, glGetError 0x%x", cur ? cur() : nullptr, glerr ? ((GAPI unsigned (*)())glerr)() : 0);
    }
    else if (frames == 10 || frames == 100 || frames == 1000 || frames % 10000 == 0) {
        lumen_log("frames presented: %ld", frames);
        if (!g_diag || frames < 100) return g_win->swapBuffers();
        gl_log_usage(frames == 100 ? "after 100 frames" : "later");
        // what is actually in the default framebuffer right before this swap
        auto gi = (GAPI void (*)(unsigned, int*))gl_get_proc_address("glGetIntegerv");
        auto bind = (GAPI void (*)(unsigned, unsigned))gl_get_proc_address("glBindFramebuffer");
        auto rp = (GAPI void (*)(int, int, int, int, unsigned, unsigned, void*))gl_get_proc_address("glReadPixels");
        int fb = -1, vp[4] = {}, rfb = -1;
        gi(0x8CA6, &fb); gi(0x0BA2, vp); gi(0x8CAA, &rfb); // GL_DRAW_FRAMEBUFFER_BINDING, GL_VIEWPORT, GL_READ_FRAMEBUFFER_BINDING
        bind(0x8CA8, 0); // GL_READ_FRAMEBUFFER
        unsigned char px[3][4] = {};
        int w = 0, h = 0; g_win->getWindowSize(w, h);
        rp(w / 2, h / 2, 1, 1, 0x1908, 0x1401, px[0]); rp(w / 4, h / 4, 1, 1, 0x1908, 0x1401, px[1]); rp(10, h - 10, 1, 1, 0x1908, 0x1401, px[2]);
        if (frames == 1000 || frames == 10000) {
            // evidence independent of X capture: the game's back buffer as a PPM next to the log
            std::vector<unsigned char> img((size_t)w * h * 4);
            rp(0, 0, w, h, 0x1908, 0x1401, img.data());
            char name[1024];
            snprintf(name, sizeof name, "%sframe-%ld.ppm", g_dump_dir.c_str(), frames); // data dir: cwd is the game's assets folder
            if (FILE* f = fopen(name, "wb")) {
                fprintf(f, "P6\n%d %d\n255\n", w, h);
                for (int y = h - 1; y >= 0; y--)
                    for (int x = 0; x < w; x++) fwrite(&img[((size_t)y * w + x) * 4], 1, 3, f);
                fclose(f);
                lumen_log("wrote %s (%dx%d back buffer before swap)", name, w, h);
            }
        }
        bind(0x8CA8, rfb);
        lumen_log("framebuffer check: draw FBO %d, viewport %d,%d %dx%d, window %dx%d, default FB pixels %u,%u,%u / %u,%u,%u / %u,%u,%u",
                  fb, vp[0], vp[1], vp[2], vp[3], w, h, px[0][0], px[0][1], px[0][2], px[1][0], px[1][1], px[1][2], px[2][0], px[2][1], px[2][2]);
    }
    if (g_win) g_win->swapBuffers();
}
static GAPI void h_swap_interval(int i) { if (g_win) g_win->setSwapInterval(i); }
static GAPI void h_start_text() { if (g_win) g_win->startTextInput(); }
static GAPI void h_stop_text() { if (g_win) g_win->stopTextInput(); }
static GAPI int h_key_from_code(int k, int meta) { return g_win ? g_win->getKeyFromKeyCode((KeyCode)k, meta) : 0; }
static GAPI void* h_gl_proc(const char* n) {
    void* p = gl_get_proc_address(n);
    static int logged;
    if (!p && logged++ < 50) lumen_log("gl_get_proc_address(%s) -> NULL", n);
    return p;
}

// ---- audio: one SDL3 device stream per open, the guest fills it from SDL's audio thread ----
void lumen_guest_thread_setup(); // shim_pthread.cpp: canary + thread identity for a host thread that runs guest code
struct HostAudio { SDL_AudioStream* s; LumenAudioCallback cb; void* user; void* buf; int cap, frame_bytes, rate; uint64_t frames, calls, t0; };

static bool audio_init() {
    static int ok = -1;
    if (ok < 0) {
        // Wine drops SDL_AUDIO_DRIVER from the environment it gives Windows programs; this name gets through (test runs: dummy)
        if (const char* d = getenv("LUMEN_AUDIO_DRIVER")) SDL_SetHint(SDL_HINT_AUDIO_DRIVER, d);
        ok = SDL_InitSubSystem(SDL_INIT_AUDIO);
        lumen_log(ok ? "audio: SDL driver %s" : "audio: SDL_InitSubSystem failed: %s", ok ? SDL_GetCurrentAudioDriver() : SDL_GetError());
    }
    return ok;
}
static void SDLCALL audio_feed(void* u, SDL_AudioStream* s, int bytes, int) {
    auto a = (HostAudio*)u;
    static thread_local bool guest_ready;
    if (!guest_ready) { lumen_guest_thread_setup(); guest_ready = true; }
    if (bytes <= 0) return;
    if (bytes > a->cap) { a->buf = realloc(a->buf, bytes); a->cap = bytes; }
    a->cb(a->user, a->buf, bytes);
    if (!SDL_PutAudioStreamData(s, a->buf, bytes)) lumen_log("audio: SDL_PutAudioStreamData failed: %s", SDL_GetError());
    a->frames += bytes / a->frame_bytes;
    a->calls++;
    uint64_t now = SDL_GetTicks();
    if (now - a->t0 >= 10000) { // proof that the guest keeps up: frames per second should equal the stream rate
        lumen_log("audio: %llu callbacks, %llu frames in %llu ms = %llu frames/s (stream %d Hz)", (unsigned long long)a->calls,
                  (unsigned long long)a->frames, (unsigned long long)(now - a->t0), (unsigned long long)(a->frames * 1000 / (now - a->t0)), a->rate);
        a->frames = a->calls = 0;
        a->t0 = now;
    }
}
static GAPI int h_audio_get_default_format(int* rate, int* channels, int* period) {
    *rate = *channels = *period = 0;
    SDL_AudioSpec spec;
    if (!audio_init() || !SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, period)) return 0;
    *rate = spec.freq;
    *channels = spec.channels;
    return 1;
}
static GAPI void* h_audio_open(int rate, int channels, int format, LumenAudioCallback cb, void* user) {
    static const SDL_AudioFormat fmts[] = {SDL_AUDIO_UNKNOWN, SDL_AUDIO_S16, SDL_AUDIO_S32, SDL_AUDIO_F32};
    if (!audio_init() || format < 1 || format > 3 || channels < 1 || rate < 1) return nullptr;
    SDL_AudioSpec spec = {fmts[format], channels, rate};
    auto a = (HostAudio*)calloc(1, sizeof(HostAudio));
    a->cb = cb;
    a->user = user;
    a->frame_bytes = SDL_AUDIO_FRAMESIZE(spec);
    a->rate = rate;
    a->t0 = SDL_GetTicks();
    a->s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_feed, a); // opens paused
    if (!a->s) { lumen_log("audio: SDL_OpenAudioDeviceStream failed: %s", SDL_GetError()); free(a); return nullptr; }
    SDL_AudioSpec dev;
    int period = 0;
    SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(a->s), &dev, &period);
    lumen_log("audio: stream %p opened: %d Hz, %d ch, %s; device %d Hz, %d ch, %s, period %d frames", (void*)a, rate, channels,
              SDL_GetAudioFormatName(spec.format), dev.freq, dev.channels, SDL_GetAudioFormatName(dev.format), period);
    return a;
}
static GAPI void h_audio_set_paused(void* p, int paused) {
    auto a = (HostAudio*)p;
    if (paused ? SDL_PauseAudioStreamDevice(a->s) : SDL_ResumeAudioStreamDevice(a->s)) lumen_log("audio: stream %p %s", p, paused ? "paused" : "started");
    else lumen_log("audio: stream %p pause(%d) failed: %s", p, paused, SDL_GetError());
}
static GAPI void h_audio_close(void* p) {
    auto a = (HostAudio*)p;
    SDL_DestroyAudioStream(a->s); // closes the device stream and joins its audio thread: no callback runs after this
    lumen_log("audio: stream %p closed", p);
    free(a->buf);
    free(a);
}

GAPI int host_http_request(const char* method, const char* url, const char* headers, const void* body, size_t body_size,
                           int timeout_ms, LumenHttpSink on_header, LumenHttpSink on_body, void* user); // host_http.cpp
GAPI int host_run_process(const char* const* argv, int timeout_ms, LumenDataSink on_out, LumenDataSink on_err, void* user,
                          int* exit_code); // host_process.cpp
GAPI void* host_sdl_get_proc_address(const char* name); // sdl_thunks.cpp
GAPI void* host_p256_generate(uint8_t x[32], uint8_t y[32]); // host_crypto.cpp
GAPI int host_p256_sign(void* key, const void* digest, size_t n, uint8_t sig[64]);
GAPI void host_p256_free(void* key);
GAPI void host_sha256(const void* data, size_t n, uint8_t out[32]);

const LumenHostApi* host_api(const std::string& game, const std::string& data, const std::string& cache) {
    static std::string sg = game, sd = data, sc = cache;
    g_dump_dir = data;
    static LumenHostApi api = {
        LUMEN_HOST_API_VERSION, sizeof(LumenHostApi), h_log,
        h_load_library, h_relocate, h_unload_library, h_dlclose_unlocked, h_get_library_base, h_get_code_region,
        h_hook_create, h_hook_delete, h_hook_add_library, h_hook_remove_library, h_hook_apply,
        h_window_create, h_make_current, h_show, h_close, h_poll, h_set_cursor_disabled, h_get_cursor_disabled,
        h_get_fullscreen, h_set_fullscreen, h_get_size, h_set_clipboard, h_swap, h_swap_interval, h_start_text,
        h_stop_text, h_key_from_code, h_gl_proc, sg.c_str(), sd.c_str(), sc.c_str(), host_http_request,
        h_audio_get_default_format, h_audio_open, h_audio_set_paused, h_audio_close, host_run_process,
        host_sdl_get_proc_address, host_p256_generate, host_p256_sign, host_p256_free, host_sha256};
    return &api;
}
