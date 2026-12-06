// Guest-callable (SysV) thunks for every GLES 3.2 + extension entry point, forwarding to ANGLE's libGLESv2.dll.
// Generated list: tools/gen_gl_thunks.py -> gl_thunks.inc.
#include "common.h"
#include <windows.h>
#include <cstring>
#include <map>
#include <vector>
#include <algorithm>
#define GL_GLES_PROTOTYPES 0
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>

#define GLF(R, N, P, A) static R (GL_APIENTRY* h_##N) P; static unsigned long n_##N; static GAPI R t_##N P { n_##N++; return h_##N A; }
#include "gl_thunks.inc"
#undef GLF

struct GlEntry { void** host; void* thunk; unsigned long* calls; };
static const std::map<std::string, GlEntry>& gl_table() {
    static const std::map<std::string, GlEntry> t = {
#define GLF(R, N, P, A) {#N, {(void**)&h_##N, (void*)&t_##N, &n_##N}},
#include "gl_thunks.inc"
#undef GLF
    };
    return t;
}

// glDebugMessageCallback* would hand a SysV callback to ANGLE: swallow it
static GAPI void gl_debug_callback_ignored(void*, const void*) { }

void* gl_get_proc_address(const char* name) {
    if (!strncmp(name, "glDebugMessageCallback", 22)) return (void*)&gl_debug_callback_ignored;
    auto& t = gl_table();
    auto it = t.find(name);
    if (it == t.end()) return nullptr;
    if (!*it->second.host) {
        static HMODULE gles = LoadLibraryA("libGLESv2.dll");
        static auto egl_proc = (void* (*)(const char*))GetProcAddress(LoadLibraryA("libEGL.dll"), "eglGetProcAddress");
        void* p = gles ? (void*)GetProcAddress(gles, name) : nullptr;
        if (!p && egl_proc) p = egl_proc(name);
        if (!p) return nullptr;
        *it->second.host = p;
    }
    return it->second.thunk;
}

// diagnostics: which GL entry points the game used so far (top N by calls), and how many distinct ones
void gl_log_usage(const char* when) {
    std::vector<std::pair<unsigned long, const char*>> v;
    for (auto& e : gl_table()) if (*e.second.calls) v.push_back({*e.second.calls, e.first.c_str()});
    std::sort(v.rbegin(), v.rend());
    std::string top;
    for (size_t i = 0; i < v.size() && i < 14; i++) top += std::string(v[i].second) + "=" + std::to_string(v[i].first) + " ";
    lumen_log("GL usage %s: %zu distinct functions called; top: %s", when, v.size(), top.c_str());
}
