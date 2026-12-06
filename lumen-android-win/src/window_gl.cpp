// Window + GLES context for the game: SDL3 with ANGLE (libEGL.dll/libGLESv2.dll, D3D11 backend).
// ANGLE because Windows VMs without a GPU driver only offer GDI OpenGL 1.1, while ANGLE falls back to WARP,
// and the game speaks GLES 3 natively (no GLCorePatch needed).
#include "common.h"
#include <SDL3/SDL.h>
#include <windows.h>
void* gl_get_proc_address(const char* name);

static SDL_Window* g_window;
static SDL_GLContext g_ctx;

bool window_gl_init(int w, int h) {
    SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1");   // GLES via libEGL.dll instead of WGL
    if (!SDL_Init(SDL_INIT_VIDEO)) { lumen_log("LAST: SDL_Init failed: %s", SDL_GetError()); return false; }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    {   // diagnose the EGL side directly, SDL only says "Could not initialize OpenGL / GLES library"
        HMODULE gles = LoadLibraryA("libGLESv2.dll"); // libEGL forwards into it and crashes if it is missing
        HMODULE egl = gles ? LoadLibraryA("libEGL.dll") : nullptr;
        if (!egl) { lumen_log("LAST: loading ANGLE failed (libGLESv2.dll %p), error %lu", (void*)gles, GetLastError()); return false; }
        else {
            auto getDisplay = (void* (*)(void*))GetProcAddress(egl, "eglGetDisplay");
            auto init = (unsigned (*)(void*, int*, int*))GetProcAddress(egl, "eglInitialize");
            auto err = (int (*)())GetProcAddress(egl, "eglGetError");
            char path[MAX_PATH] = "";
            GetModuleFileNameA(egl, path, MAX_PATH);
            lumen_log("EGL probe: %s getDisplay=%p init=%p", path, (void*)getDisplay, (void*)init);
            if (!getDisplay || !init || !err) return false;
            int maj = 0, min = 0;
            void* d = getDisplay(nullptr);
            unsigned ok = init(d, &maj, &min);
            lumen_log("EGL probe: display %p, eglInitialize %u (EGL %d.%d), error 0x%x", d, ok, maj, min, err());
        }
    }
    g_window = SDL_CreateWindow("Minecraft (Lumen)", w, h, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    if (!g_window) { lumen_log("LAST: SDL_CreateWindow failed: %s", SDL_GetError()); return false; }
    lumen_log("window created %dx%d (video driver %s)", w, h, SDL_GetCurrentVideoDriver());
    g_ctx = SDL_GL_CreateContext(g_window);
    if (!g_ctx) { lumen_log("LAST: GLES 3.0 context failed: %s", SDL_GetError()); return false; }
    auto getString = (const char* (*)(unsigned))SDL_GL_GetProcAddress("glGetString");
    lumen_log("[GL] Vendor: %s", getString(0x1F00));
    lumen_log("[GL] Renderer: %s", getString(0x1F01));
    lumen_log("[GL] Version: %s", getString(0x1F02));
    // one cleared frame so a screenshot shows the window is live
    auto clearColor = (void (*)(float, float, float, float))SDL_GL_GetProcAddress("glClearColor");
    auto clear = (void (*)(unsigned))SDL_GL_GetProcAddress("glClear");
    // the same through the guest-side SysV thunks (float arguments included)
    auto tGetString = (GAPI const char* (*)(unsigned))gl_get_proc_address("glGetString");
    auto tClearColor = (GAPI void (*)(float, float, float, float))gl_get_proc_address("glClearColor");
    auto tClear = (GAPI void (*)(unsigned))gl_get_proc_address("glClear");
    auto tReadPixels = (GAPI void (*)(int, int, int, int, unsigned, unsigned, void*))gl_get_proc_address("glReadPixels");
    lumen_log("GL thunk check: glGetString(GL_RENDERER) via SysV thunk = %s", tGetString ? tGetString(0x1F01) : "(no thunk)");
    tClearColor(0.2f, 0.4f, 0.8f, 1.f);
    tClear(0x4000);
    unsigned char px[4] = {};
    tReadPixels(0, 0, 1, 1, 0x1908 /*GL_RGBA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, px);
    lumen_log("GL thunk check: clear color read back %u %u %u %u (expect ~51 102 204 255)", px[0], px[1], px[2], px[3]);
    (void)clearColor; (void)clear;
    SDL_GL_SwapWindow(g_window);
    return true;
}

// diagnostic (LUMEN_GL_TEST_THREAD=1): render + present from a second thread, like the game's render thread does
#include <thread>
void window_gl_pump(int ms);
void window_gl_thread_test(int ms) {
    SDL_GL_MakeCurrent(g_window, nullptr);
    std::thread t([ms] {
        SDL_GL_MakeCurrent(g_window, g_ctx);
        auto clearColor = (void (*)(float, float, float, float))SDL_GL_GetProcAddress("glClearColor");
        auto clear = (void (*)(unsigned))SDL_GL_GetProcAddress("glClear");
        for (Uint64 end = SDL_GetTicks() + ms; SDL_GetTicks() < end;) { clearColor(0.8f, 0.2f, 0.2f, getenv("LUMEN_GL_TEST_ALPHA0") ? 0.f : 1.f); clear(0x4000); SDL_GL_SwapWindow(g_window); SDL_Delay(16); }
        SDL_GL_MakeCurrent(g_window, nullptr);
    });
    window_gl_pump(ms);
    t.join();
    lumen_log("GL thread test done (expect a red window)");
}

void window_gl_pump(int ms) {
    for (Uint64 end = SDL_GetTicks() + ms; SDL_GetTicks() < end;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) if (e.type == SDL_EVENT_QUIT) return;
        SDL_Delay(16);
    }
}
