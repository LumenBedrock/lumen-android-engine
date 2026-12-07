// sdl_get_proc_address of lumen_host_api.h: the game window's SDL3 (SDL3.dll, game-window's SDL3 backend) for Linux mods
// that call the launcher's SDL (liblumen.so). Plain functions are SYSV() thunks; the ones that take a callback get a
// reverse thunk that calls the guest's SysV callback, which may run on an SDL thread (raw mouse input on Windows).
#include "common.h"
#include <windows.h>
#include <SDL3/SDL.h>
#include <cstring>

void lumen_guest_thread_setup(); // shim_pthread.cpp
// guest threads already carry a canary; a thread SDL made gets one before it first runs guest code
static void guest_ready() {
    static thread_local bool ready;
    if (ready) return;
    ready = true;
    if (TlsGetValue(g_canary_tls_index)) return;
    lumen_guest_thread_setup();
    lumen_log("sdl: guest callback on SDL thread %lu, set up for guest code", GetCurrentThreadId());
}

typedef GAPI bool (*GFilter)(void*, SDL_Event*);
struct Filter { GFilter fn; void* user; };
static bool SDLCALL rev_filter(void* u, SDL_Event* e) { guest_ready(); auto f = (Filter*)u; return f->fn(f->user, e); }
static Filter g_filter; // SDL's one event filter slot
static GAPI void t_SetEventFilter(GFilter fn, void* u) {
    SDL_SetEventFilter(nullptr, nullptr); // SDL calls filters under its lock: none runs while the slot changes
    g_filter = {fn, u};
    if (fn) SDL_SetEventFilter(rev_filter, &g_filter);
    lumen_log("sdl: event filter %s", fn ? "set" : "cleared");
}
// shortcut: reports only the guest's own filter; game-window sets no SDL filter, so there is no host one to chain to
static GAPI bool t_GetEventFilter(GFilter* fn, void** u) {
    if (fn) *fn = g_filter.fn;
    if (u) *u = g_filter.user;
    return g_filter.fn;
}
static GAPI bool t_AddEventWatch(GFilter fn, void* u) {
    auto f = new Filter{fn, u}; // shortcut: never freed, the mod never removes a watch
    if (SDL_AddEventWatch(rev_filter, f)) return lumen_log("sdl: event watch added"), true;
    delete f;
    return false;
}

typedef GAPI void (*GMain)(void*);
struct Main { GMain fn; void* user; };
static void SDLCALL rev_main(void* u) {
    guest_ready();
    static bool logged;
    if (!logged) logged = true, lumen_log("sdl: first main-thread call runs on thread %lu", GetCurrentThreadId());
    auto m = (Main*)u;
    m->fn(m->user);
    delete m;
}
static GAPI bool t_RunOnMainThread(GMain fn, void* u, bool wait) {
    static bool logged;
    if (!logged) logged = true, lumen_log("sdl: first SDL_RunOnMainThread (wait %d, caller on SDL's main thread %d)", wait, SDL_IsMainThread());
    auto m = new Main{fn, u};
    if (SDL_RunOnMainThread(rev_main, m, wait)) return true;
    delete m;
    return false;
}

typedef GAPI const void* (*GClipData)(void*, const char*, size_t*);
typedef GAPI void (*GClipCleanup)(void*);
struct Clip { GClipData data; GClipCleanup cleanup; void* user; };
static const void* SDLCALL rev_clip_data(void* u, const char* mime, size_t* size) { guest_ready(); auto c = (Clip*)u; return c->data(c->user, mime, size); }
static void SDLCALL rev_clip_cleanup(void* u) { guest_ready(); auto c = (Clip*)u; if (c->cleanup) c->cleanup(c->user); delete c; }
static GAPI bool t_SetClipboardData(GClipData data, GClipCleanup cleanup, void* u, const char** mimes, size_t n) {
    if (!data) return SDL_SetClipboardData(nullptr, nullptr, nullptr, mimes, n);
    // on failure SDL may have kept the cleanup: the Clip is leaked rather than freed twice (the mod does the same)
    return SDL_SetClipboardData(rev_clip_data, rev_clip_cleanup, new Clip{data, cleanup, u}, mimes, n);
}

static const struct { const char* name; void* fn; } k_sdl[] = {
    {"SDL_PushEvent", SYSV(SDL_PushEvent)},
    {"SDL_GetTicksNS", SYSV(SDL_GetTicksNS)},
    {"SDL_GetMouseState", SYSV(SDL_GetMouseState)},
    {"SDL_GetMouseFocus", SYSV(SDL_GetMouseFocus)},
    {"SDL_GetKeyboardFocus", SYSV(SDL_GetKeyboardFocus)},
    {"SDL_TextInputActive", SYSV(SDL_TextInputActive)},
    {"SDL_GetWindowSize", SYSV(SDL_GetWindowSize)},
    {"SDL_GetWindowID", SYSV(SDL_GetWindowID)},
    {"SDL_SetWindowRelativeMouseMode", SYSV(SDL_SetWindowRelativeMouseMode)},
    {"SDL_GetWindowRelativeMouseMode", SYSV(SDL_GetWindowRelativeMouseMode)},
    {"SDL_SetWindowMouseRect", SYSV(SDL_SetWindowMouseRect)},
    {"SDL_GetWindowMouseRect", SYSV(SDL_GetWindowMouseRect)},
    {"SDL_WarpMouseInWindow", SYSV(SDL_WarpMouseInWindow)},
    {"SDL_GetWindowFlags", SYSV(SDL_GetWindowFlags)},
    {"SDL_IsMainThread", SYSV(SDL_IsMainThread)},
    {"SDL_FlushEvent", SYSV(SDL_FlushEvent)},
    {"SDL_GetKeyFromScancode", SYSV(SDL_GetKeyFromScancode)},
    {"SDL_OpenURL", SYSV(SDL_OpenURL)},
    {"SDL_GL_SetSwapInterval", SYSV(SDL_GL_SetSwapInterval)},
    {"SDL_GL_GetSwapInterval", SYSV(SDL_GL_GetSwapInterval)},
    {"SDL_RunOnMainThread", (void*)t_RunOnMainThread},
    {"SDL_SetEventFilter", (void*)t_SetEventFilter},
    {"SDL_GetEventFilter", (void*)t_GetEventFilter},
    {"SDL_AddEventWatch", (void*)t_AddEventWatch},
    {"SDL_SetClipboardData", (void*)t_SetClipboardData},
};

GAPI void* host_sdl_get_proc_address(const char* name) {
    for (auto& e : k_sdl)
        if (!strcmp(e.name, name)) return e.fn;
    lumen_log("sdl_get_proc_address(%s) -> NULL", name);
    return nullptr;
}
