/* lumen_host_api.h - the only interface between the guest core (liblumen-core.so, built with the
 * Android NDK, runs as Android x86_64 code inside the host process) and the host program
 * (lumen-android.exe on Windows; later the same on Linux/macOS).
 * Every function pointer here uses the guest calling convention (SysV x86_64): the host implements
 * them as __attribute__((sysv_abi)) functions, the guest calls them like any C function.
 * Strings are UTF-8. Returned strings stay owned by the host unless stated otherwise.
 * The host passes the table to lumen_core_main(); the guest keeps the pointer. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#define LUMEN_GUEST_ABI __attribute__((sysv_abi))
#else
#define LUMEN_GUEST_ABI
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define LUMEN_HOST_API_VERSION 1

typedef struct LumenSymbol { const char* name; void* value; } LumenSymbol;

/* window / input events, delivered by the host to the guest's event callback (same meaning as the
 * callbacks of game-window's GameWindow; key codes are game-window's KeyCode values) */
enum LumenEventType {
    LUMEN_EV_DRAW = 1,
    LUMEN_EV_WINDOW_SIZE,        /* i0 = width, i1 = height */
    LUMEN_EV_MOUSE_BUTTON,       /* d0 = x, d1 = y, i0 = button, i1 = 0 press / 1 release */
    LUMEN_EV_MOUSE_POSITION,     /* d0 = x, d1 = y */
    LUMEN_EV_MOUSE_RELATIVE,     /* d0 = dx, d1 = dy */
    LUMEN_EV_MOUSE_SCROLL,       /* d0 = x, d1 = y, d2 = dx, d3 = dy */
    LUMEN_EV_TOUCH_START,        /* i0 = id, d0 = x, d1 = y */
    LUMEN_EV_TOUCH_UPDATE,
    LUMEN_EV_TOUCH_END,
    LUMEN_EV_KEYBOARD,           /* i0 = KeyCode, i1 = 0 press / 1 repeat / 2 release, i2 = modifiers */
    LUMEN_EV_KEYBOARD_TEXT,      /* text */
    LUMEN_EV_DROP,               /* text = path */
    LUMEN_EV_PASTE,              /* text */
    LUMEN_EV_GAMEPAD_STATE,      /* i0 = gamepad id, i1 = connected */
    LUMEN_EV_GAMEPAD_BUTTON,     /* i0 = gamepad id, i1 = GamepadButtonId, i2 = pressed */
    LUMEN_EV_GAMEPAD_AXIS,       /* i0 = gamepad id, i1 = GamepadAxisId, f0 = value */
    LUMEN_EV_CLOSE
};
typedef struct LumenEvent {
    int32_t type;
    int32_t i0, i1, i2;
    double d0, d1, d2, d3;
    float f0;
    const char* text;
} LumenEvent;
typedef void (LUMEN_GUEST_ABI *LumenEventCallback)(void* user, const LumenEvent* ev);

/* audio_open sample formats: interleaved, native endian */
enum { LUMEN_AUDIO_S16 = 1, LUMEN_AUDIO_S32 = 2, LUMEN_AUDIO_F32 = 3 };
/* fills all `bytes` of `data` with the next samples; runs on a host audio thread, so it must not block long */
typedef void (LUMEN_GUEST_ABI *LumenAudioCallback)(void* user, void* data, int bytes);

/* receives response header lines or body bytes of http_request */
typedef void (LUMEN_GUEST_ABI *LumenHttpSink)(void* user, const char* data, size_t size);
enum { LUMEN_HTTP_ERR_RESOLVE = -1, LUMEN_HTTP_ERR_CONNECT = -2, LUMEN_HTTP_ERR_OTHER = -3 };

/* receives output bytes of run_process */
typedef void (LUMEN_GUEST_ABI *LumenDataSink)(void* user, const char* data, size_t size);
enum { LUMEN_PROC_ERR_START = -1, LUMEN_PROC_ERR_TIMEOUT = -2 };

typedef struct LumenHostApi {
    uint32_t version;            /* LUMEN_HOST_API_VERSION */
    uint32_t size;               /* sizeof(LumenHostApi) as built by the host */

    /* logging into the host's log file; level: 2 verbose .. 6 error (Android priorities) */
    void (LUMEN_GUEST_ABI *log)(int level, const char* tag, const char* msg);

    /* host linker (mcpelauncher/linker.h). dlopen/dlsym/dladdr/dl_iterate_phdr/android_dlopen_ext are
     * also available to the guest through its normal libdl; these are the extras libdl has not. */
    void* (LUMEN_GUEST_ABI *load_library)(const char* name, size_t count, const LumenSymbol* symbols);
    void (LUMEN_GUEST_ABI *relocate)(void* handle, size_t count, const LumenSymbol* symbols);
    int (LUMEN_GUEST_ABI *unload_library)(void* handle);
    int (LUMEN_GUEST_ABI *dlclose_unlocked)(void* handle);
    size_t (LUMEN_GUEST_ABI *get_library_base)(void* handle);
    void (LUMEN_GUEST_ABI *get_library_code_region)(void* handle, size_t* base, size_t* size);

    /* hooks (mcpelauncher-core HookManager, lives in the host because it edits linker state) */
    void* (LUMEN_GUEST_ABI *hook_create)(void* lib, const char* symbol, void* replacement, void** orig);
    void (LUMEN_GUEST_ABI *hook_delete)(void* hook);
    void (LUMEN_GUEST_ABI *hook_add_library)(void* lib);
    void (LUMEN_GUEST_ABI *hook_remove_library)(void* lib);
    void (LUMEN_GUEST_ABI *hook_apply)(void);

    /* the game window (one window; GLES context created by the host, current on the creating thread) */
    int (LUMEN_GUEST_ABI *window_create)(const char* title, int width, int height, LumenEventCallback cb, void* user);
    void (LUMEN_GUEST_ABI *window_make_current)(int current);
    void (LUMEN_GUEST_ABI *window_show)(void);
    void (LUMEN_GUEST_ABI *window_close)(void);
    void (LUMEN_GUEST_ABI *window_poll_events)(void);           /* calls the event callback on this thread */
    void (LUMEN_GUEST_ABI *window_set_cursor_disabled)(int disabled);
    int (LUMEN_GUEST_ABI *window_get_cursor_disabled)(void);
    int (LUMEN_GUEST_ABI *window_get_fullscreen)(void);
    void (LUMEN_GUEST_ABI *window_set_fullscreen)(int fullscreen);
    void (LUMEN_GUEST_ABI *window_get_size)(int* width, int* height);
    void (LUMEN_GUEST_ABI *window_set_clipboard_text)(const char* text);
    void (LUMEN_GUEST_ABI *window_swap_buffers)(void);
    void (LUMEN_GUEST_ABI *window_set_swap_interval)(int interval);
    void (LUMEN_GUEST_ABI *window_start_text_input)(void);
    void (LUMEN_GUEST_ABI *window_stop_text_input)(void);
    int (LUMEN_GUEST_ABI *window_get_key_from_keycode)(int keycode, int meta_state);

    /* GLES 2/3 + extension entry points as guest-callable (SysV) functions, NULL if unknown */
    void* (LUMEN_GUEST_ABI *gl_get_proc_address)(const char* name);

    /* paths chosen by the host (end with '/') */
    const char* game_dir;        /* the unpacked game: lib/x86_64, assets, AndroidManifest.xml */
    const char* data_dir;        /* fresh per-user data folder */
    const char* cache_dir;

    /* ---- added later: check size (offsetof + sizeof) before using a field below ---- */

    /* one HTTP(S) request (Windows: libcurl + OpenSSL, set up like the Linux engine's curl handle: libcurl's defaults,
     * so no redirects, no cookies, no decompression). method GET, HEAD, PUT and POST map to curl's request kinds, others
     * are a custom verb (with the body sent as POST data if there is one). Blocks: call it from a worker thread.
     * headers: "Name: value" lines joined by "\r\n" as given to CURLOPT_HTTPHEADER, or NULL. on_header gets the status line, then one header line
     * per call (no line end); on_body gets the body in chunks. timeout_ms 0 = no limit (curl default, as on Linux).
     * Returns the HTTP status (> 0) or LUMEN_HTTP_ERR_* (< 0). */
    int (LUMEN_GUEST_ABI *http_request)(const char* method, const char* url, const char* headers, const void* body,
                                        size_t body_size, int timeout_ms, LumenHttpSink on_header, LumenHttpSink on_body,
                                        void* user);

    /* PCM output on the default output device (the host converts to the device's format and follows default-device
     * changes). audio_get_default_format gives the device's own rate, channels and period (0 = unknown) and returns 0
     * when the host has no audio. audio_open returns a paused stream or NULL; audio_set_paused(s, 0) starts the
     * callback. audio_close waits for a running callback to return, then frees the stream. */
    int (LUMEN_GUEST_ABI *audio_get_default_format)(int* rate, int* channels, int* period_frames);
    void* (LUMEN_GUEST_ABI *audio_open)(int rate, int channels, int format, LumenAudioCallback cb, void* user);
    void (LUMEN_GUEST_ABI *audio_set_paused)(void* stream, int paused);
    void (LUMEN_GUEST_ABI *audio_close)(void* stream);

    /* runs a program (argv[0] = its path, NULL-terminated) without a window, with empty stdin, and waits for it to exit
     * (timeout_ms 0 = no limit; after the limit it is killed). Its stdout/stderr come in chunks to on_stdout/on_stderr
     * (either may be NULL). Returns 0 and sets *exit_code, or LUMEN_PROC_ERR_* (< 0). Blocks: not on the render thread. */
    int (LUMEN_GUEST_ABI *run_process)(const char* const* argv, int timeout_ms, LumenDataSink on_stdout, LumenDataSink on_stderr,
                                       void* user, int* exit_code);

    /* SDL3 functions of the game window's own SDL as guest-callable (SysV) functions, NULL if not offered (the ones a Linux
     * mod reaches through mcpelauncher_host_dlsym on "libSDL3.so.0"). Callbacks the guest passes in (event filter/watch,
     * SDL_RunOnMainThread, clipboard data) run guest code, possibly on an SDL-owned thread. */
    void* (LUMEN_GUEST_ABI *sdl_get_proc_address)(const char* name);

    /* crypto for the game's XAL sign-in (Ecdsa/ShaHasher JNI classes): the host's OpenSSL.
     * p256_generate makes a P-256 key, writes its public point (big-endian x, y) and returns a handle (NULL on failure).
     * p256_sign signs a digest as given (no hashing) and writes r || s (32 + 32 bytes); 0 = ok. sha256: one-shot hash. */
    void* (LUMEN_GUEST_ABI *p256_generate)(uint8_t x[32], uint8_t y[32]);
    int (LUMEN_GUEST_ABI *p256_sign)(void* key, const void* digest, size_t size, uint8_t sig[64]);
    void (LUMEN_GUEST_ABI *p256_free)(void* key);
    void (LUMEN_GUEST_ABI *sha256)(const void* data, size_t size, uint8_t out[32]);
} LumenHostApi;

/* exported by liblumen-core.so: runs the launcher after the host set up linker + libc/libm/liblog/libdl;
 * argv as for mcpelauncher-client (e.g. -dg, -dd, -m). Returns the process exit code. */
typedef int (LUMEN_GUEST_ABI *lumen_core_main_t)(const LumenHostApi* api, int argc, char** argv);

#ifdef __cplusplus
}
#endif
