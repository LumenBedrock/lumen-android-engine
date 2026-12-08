// lumen-android.exe: loads the Android x86_64 Minecraft libraries into a Windows process.
// Stage 1: libc++_shared.so + a call into it. Stage 2: game libraries incl. libminecraftpe DT_INIT (pairip).
#include "common.h"
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <cstring>
#include <set>
#include <vector>
#include <mcpelauncher/linker.h>
#include <SDL3/SDL.h>

void* make_missing_stub(const char* name);
void note_missing_stub(const char* lib, const char* name, bool data);
void lumen_guest_thread_setup();
#include "../include/lumen_host_api.h"
const LumenHostApi* host_api(const std::string& game, const std::string& data, const std::string& cache);
bool window_gl_init(int w, int h);
void window_gl_pump(int ms);
void window_gl_thread_test(int ms);

static std::string g_exe_dir, g_lib_dir, g_mod_dir;
static int g_stage = 4; // the game; 1-3 are loader self-tests
static SymbolMap g_libc;
static void* g_libc_handle;

// ---------------- ELF dynamic symbols of a file ----------------
struct ElfSyms { std::vector<std::pair<std::string, int>> imports; std::vector<std::string> exports; };
static bool read_elf_syms(const std::string& path, ElfSyms& out) {
    FILE* f = _wfopen(std::wstring(path.begin(), path.end()).c_str(), L"rb");
    if (!f) return false;
    auto rd = [&](uint64_t off, void* b, size_t n) { _fseeki64(f, off, SEEK_SET); return fread(b, 1, n, f) == n; };
    struct { uint8_t ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff; uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } eh;
    struct Sh { uint32_t name, type; uint64_t flags, addr, offset, size; uint32_t link, info; uint64_t align, entsize; };
    struct Sym { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; };
    bool ok = rd(0, &eh, sizeof eh) && !memcmp(eh.ident, "\x7f" "ELF", 4);
    std::vector<Sh> sh(ok ? eh.shnum : 0);
    ok = ok && rd(eh.shoff, sh.data(), sh.size() * sizeof(Sh));
    for (size_t i = 0; ok && i < sh.size(); i++) {
        if (sh[i].type != 11) continue; // SHT_DYNSYM
        std::vector<Sym> syms(sh[i].size / sizeof(Sym));
        std::string strs(sh[sh[i].link].size, '\0');
        ok = rd(sh[i].offset, syms.data(), syms.size() * sizeof(Sym)) && rd(sh[sh[i].link].offset, &strs[0], strs.size());
        for (size_t s = 1; ok && s < syms.size(); s++) {
            int bind = syms[s].info >> 4, type = syms[s].info & 15;
            std::string name = strs.c_str() + syms[s].name;
            if (syms[s].shndx == 0) { if (bind == 1) out.imports.push_back({name, type}); }
            else if (bind == 1 || bind == 2) out.exports.push_back(name);
        }
    }
    fclose(f);
    return ok;
}

// called by the linker for an import nobody provides: give it a logging stub in libc.so (code) or zeroed memory (data)
extern "C" bool lumen_win_missing_symbol(const char* name, const char* lib, int elf_type) {
    if (g_libc.count(name)) {
        // libc.so has it, so this library's lookup scope does not include libc.so: report instead of shadowing libc
        static int n;
        if (n++ < 20) lumen_log("lookup of %s from %s failed although libc.so provides it", name, lib);
        return false;
    }
    bool data = elf_type == 1 || elf_type == 6; // STT_OBJECT, STT_TLS
    void* v = data ? calloc(1, 4096) : make_missing_stub(name);
    linker::relocate(g_libc_handle, {{name, v}});
    note_missing_stub(lib, name, data);
    return true;
}

static void* load_guest(const std::string& path, int flags = 0) {
    lumen_log("dlopen %s", path.c_str());
    void* h = linker::dlopen(path.c_str(), flags);
    if (!h) lumen_log("LAST: dlopen %s failed: %s", path.c_str(), linker::dlerror());
    else lumen_log("dlopen done %s", path.c_str());
    return h;
}

static void add_fake_lib(const char* name, const SymbolMap& m) {
    void* h = linker::load_library(name, m);
    if (!strcmp(name, "libc.so")) g_libc_handle = h;
}

// ---------------- libdl for the guest (SysV wrappers around the linker) ----------------
// "/C:/..." (the POSIX form g_dladdr answers) back to "C:/..." for the linker
static const char* win_path(const char* n) { return n && n[0] == '/' && n[1] && n[2] == ':' ? n + 1 : n; }
static GAPI void* g_dlopen(const char* name, int flags) {
    name = win_path(name);
    void* h = __loader_dlopen(name, flags, __builtin_return_address(0));
    if (!h && name && !strchr(name, '/')) {
        std::string p = g_lib_dir + name;   // no LD_LIBRARY_PATH: Windows paths contain ':'
        if (GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES) h = __loader_dlopen(p.c_str(), flags, __builtin_return_address(0));
    }
    lumen_log("guest dlopen(%s, 0x%x) -> %p%s%s", name ? name : "NULL", flags, h, h ? "" : " ", h ? "" : linker::dlerror());
    return h;
}
static GAPI void* g_dlsym(void* h, const char* s) {
    void* r = __loader_dlsym(h, s, __builtin_return_address(0));
    static int logged;
    if (!r && logged++ < 100) lumen_log("guest dlsym(%p, %s) -> NULL", h, s);
    return r;
}
static GAPI int g_dlclose(void* h) { return __loader_dlclose(h); }
static GAPI char* g_dlerror() { return __loader_dlerror(); }
// the compat mod takes the game's lib folder from dladdr(libc++_shared) and needs an absolute POSIX path there
// (libc++ sees "C:/..." as relative and skips the libmaesdk.so swap): answer "/C:/dir/file", which host_path maps back
static GAPI int g_dladdr(const void* a, Dl_info* i) {
    int r = __loader_dladdr(a, i);
    if (r && i->dli_fname && i->dli_fname[0] && i->dli_fname[1] == ':') {
        std::string posix = std::string("/") + i->dli_fname;
        for (size_t k; (k = posix.find("//")) != std::string::npos;) posix.erase(k, 1);
        static SRWLOCK lock = SRWLOCK_INIT;
        static std::set<std::string> names; // dli_fname must stay valid like the linker's own name
        AcquireSRWLockExclusive(&lock);
        i->dli_fname = names.insert(posix).first->c_str();
        ReleaseSRWLockExclusive(&lock);
    }
    return r;
}
static GAPI void* g_dlvsym(void* h, const char* s, const char*) { return __loader_dlsym(h, s, __builtin_return_address(0)); }
static GAPI void* g_android_dlopen_ext(const char* n, int f, const android_dlextinfo* e) { return __loader_android_dlopen_ext(win_path(n), f, e, __builtin_return_address(0)); }
static GAPI int g_target_sdk() { return 30; }
typedef GAPI int (*guest_iter_cb)(void* info, size_t size, void* data);
struct IterCtx { guest_iter_cb cb; void* data; };
static int host_iter_cb(struct dl_phdr_info* info, size_t size, void* d) { auto c = (IterCtx*)d; return c->cb(info, size, c->data); }
static GAPI int g_dl_iterate_phdr(guest_iter_cb cb, void* data) { IterCtx c{cb, data}; return __loader_dl_iterate_phdr(host_iter_cb, &c); }

// ---------------- liblog ----------------
typedef GAPI int (*guest_vsnprintf_t)(char*, size_t, const char*, __builtin_sysv_va_list);
static guest_vsnprintf_t g_vsn;
static const char* prio_name(int p) { static const char* n[] = {"?", "?", "V", "D", "I", "W", "E", "F", "S"}; return p >= 0 && p <= 8 ? n[p] : "?"; }
static GAPI int g_log_write(int prio, const char* tag, const char* msg) { lumen_log("[%s/%s] %s", prio_name(prio), tag ? tag : "", msg ? msg : ""); return 1; }
static GAPI int g_log_vprint(int prio, const char* tag, const char* fmt, __builtin_sysv_va_list ap) {
    char buf[4096];
    g_vsn(buf, sizeof buf, fmt, ap);
    return g_log_write(prio, tag, buf);
}
static GAPI int g_log_print(int prio, const char* tag, const char* fmt, ...) {
    __builtin_sysv_va_list ap;
    __builtin_sysv_va_start(ap, fmt);
    char buf[4096];
    g_vsn(buf, sizeof buf, fmt, ap);
    __builtin_sysv_va_end(ap);
    return g_log_write(prio, tag, buf);
}
[[noreturn]] static GAPI void g_log_assert(const char* cond, const char* tag, const char* fmt, ...) {
    __builtin_sysv_va_list ap;
    __builtin_sysv_va_start(ap, fmt);
    char buf[4096] = "";
    if (fmt) g_vsn(buf, sizeof buf, fmt, ap);
    __builtin_sysv_va_end(ap);
    lumen_log("LAST: __android_log_assert(%s) [%s] %s", cond ? cond : "", tag ? tag : "", buf);
    ExitProcess(134);
}
static GAPI int g_log_buf_write(int, int prio, const char* tag, const char* msg) { return g_log_write(prio, tag, msg); }
static GAPI int g_log_is_loggable(int, const char*, int) { return 1; }

static GAPI void g_menu_noop() {}

// ---------------- stage 4: the guest core (liblumen-core.so, NDK-built engine) runs the launcher ----------------
static int run_core() {
    std::string core = g_exe_dir + "liblumen-core.so";
    if (GetFileAttributesA(core.c_str()) == INVALID_FILE_ATTRIBUTES) core = g_exe_dir + "../build-guest-core/liblumen-core.so";
    void* h = load_guest(core);
    if (!h) return 40;
    auto core_main = (lumen_core_main_t)linker::dlsym(h, "lumen_core_main");
    if (!core_main) { lumen_log("LAST: lumen_core_main not exported by %s", core.c_str()); return 41; }
    add_fake_lib("libmcpelauncher_menu.so", {{"mcpelauncher_addmenu", (void*)g_menu_noop}, {"mcpelauncher_show_window", (void*)g_menu_noop},
                                             {"mcpelauncher_close_window", (void*)g_menu_noop}}); // shortcut: no menu bar on Windows yet
    std::string sqlite = g_exe_dir + "libsqliteX.so";
    if (GetFileAttributesA(sqlite.c_str()) != INVALID_FILE_ATTRIBUTES) _putenv_s("LUMEN_SQLITE_PATH", sqlite.c_str());
    std::string cache = g_data_dir + "cache/";
    CreateDirectoryA(cache.c_str(), nullptr);
    std::vector<std::string> args = {"lumen-core", "-dg", g_game_dir, "-dd", g_data_dir, "-dc", cache};
    if (!g_mod_dir.empty()) { args.push_back("-m"); args.push_back(g_mod_dir); }
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(&a[0]);
    argv.push_back(nullptr);
    lumen_log("calling lumen_core_main of %s", core.c_str());
    int rc = core_main(host_api(g_game_dir, g_data_dir, cache), (int)args.size(), argv.data());
    lumen_log("lumen_core_main returned %d", rc);
    return rc;
}

// ---------------- the guest work, on a thread with a fully committed stack ----------------
static int run_guest() {
    lumen_guest_thread_setup();
    linker::init();
    linker::update_LD_LIBRARY_PATH(g_lib_dir.c_str()); // ';'-separated on Windows (patched linker)
    lumen_log("linker initialized, library path %s", g_lib_dir.c_str());
    void* libdl = linker::dlopen("libdl.so", 0);
    SymbolMap dl = {{"dlopen", (void*)g_dlopen}, {"dlsym", (void*)g_dlsym}, {"dlclose", (void*)g_dlclose}, {"dlerror", (void*)g_dlerror},
                    {"dladdr", (void*)g_dladdr}, {"dlvsym", (void*)g_dlvsym}, {"dl_iterate_phdr", (void*)g_dl_iterate_phdr},
                    {"android_dlopen_ext", (void*)g_android_dlopen_ext}, {"android_get_application_target_sdk_version", (void*)g_target_sdk}};
    linker::relocate(libdl, dl);

    shim_libc_symbols(g_libc);
    shim_pthread_symbols(g_libc);
    shim_net_symbols(g_libc);
    for (auto& s : dl) g_libc[s.first] = s.second; // some guests look these up in libc.so
    g_vsn = (guest_vsnprintf_t)g_libc["vsnprintf"];
    add_fake_lib("libc.so", g_libc);
    add_fake_lib("libm.so", {});
    add_fake_lib("liblog.so", {{"__android_log_print", (void*)g_log_print}, {"__android_log_vprint", (void*)g_log_vprint},
                               {"__android_log_write", (void*)g_log_write}, {"__android_log_assert", (void*)g_log_assert},
                               {"__android_log_buf_write", (void*)g_log_buf_write}, {"__android_log_is_loggable", (void*)g_log_is_loggable}});
    if (g_stage >= 4) return run_core();
    // stage 1/2: these are pure stub libraries; missing imports get logging stubs from lumen_win_missing_symbol
    for (const char* n : {"libandroid.so", "libEGL.so", "libGLESv2.so", "libOpenSLES.so", "libz.so", "libstdc++.so", "libaaudio.so", "libGLESv1_CM.so"})
        add_fake_lib(n, {});
    lumen_log("libc shim: %zu symbols", g_libc.size());

    void* cxx = load_guest(g_lib_dir + "libc++_shared.so");
    if (!cxx) return 10;
    typedef GAPI char* (*demangle_t)(const char*, char*, size_t*, int*);
    auto demangle = (demangle_t)linker::dlsym(cxx, "__cxa_demangle");
    int status = -9;
    char* dm = demangle ? demangle("_ZNSt6__ndk112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6appendEPKcm", nullptr, nullptr, &status) : nullptr;
    lumen_log("stage 1: __cxa_demangle via SysV pointer -> status %d, \"%s\"", status, dm ? dm : "(null)");
    if (!dm || status != 0) return 11;
    if (g_stage < 2) return 0;
    // Android's libstdc++.so provides operator new/delete and __cxa_*; libfmod needs them from there
    ElfSyms cs;
    read_elf_syms(g_lib_dir + "libc++_shared.so", cs);
    SymbolMap stdcxx;
    for (auto& n : cs.exports)
        if (!n.compare(0, 3, "_Zn") || !n.compare(0, 3, "_Zd") || !n.compare(0, 6, "__cxa_")) stdcxx[n] = linker::dlsym(cxx, n.c_str());
    linker::relocate(linker::dlopen("libstdc++.so", 0), stdcxx);

    std::string patched_pf = g_mod_dir + "patches/libPlayFabMultiplayer.so";
    // dependency order, so every DT_NEEDED is already loaded (no LD_LIBRARY_PATH: Windows paths contain ':')
    std::vector<std::string> order = {g_lib_dir + "libfmod.so", g_lib_dir + "libpairipcore.so", g_lib_dir + "libHttpClient.Android.so",
                                      GetFileAttributesA(patched_pf.c_str()) != INVALID_FILE_ATTRIBUTES ? patched_pf : g_lib_dir + "libPlayFabMultiplayer.so",
                                      g_lib_dir + "libmaesdk.so", g_lib_dir + "libminecraftpe.so"};
    void* mc = nullptr;
    for (auto& p : order) {
        void* h = load_guest(p);
        if (!h) return 20;
        mc = h;
    }
    lumen_log("stage 2: libminecraftpe.so loaded (DT_INIT + INIT_ARRAY returned), JNI_OnLoad at %p, ANativeActivity_onCreate at %p",
              linker::dlsym(mc, "JNI_OnLoad"), linker::dlsym(mc, "ANativeActivity_onCreate"));
    if (g_stage < 3) return 0;
    // stage 3 (partial): window + GLES context; the game's JNI_OnLoad/GameActivity start needs the JNI layer (not built yet)
    if (!window_gl_init(1280, 720)) return 30;
    if (getenv("LUMEN_GL_TEST_THREAD")) window_gl_thread_test(6000);
    else window_gl_pump(3000);
    return 0;
}

static DWORD WINAPI guest_thread(void*) { return (DWORD)run_guest(); }

static std::string slashes(std::string s) { for (auto& c : s) if (c == '\\') c = '/'; if (!s.empty() && s.back() != '/') s += '/'; return s; }

// Keep 64 KiB..1 MiB unmapped (PAGE_NOACCESS reservation) before anything allocates: mods probe low addresses
// (liblumen's safe_read self-test reads 0x10040) and expect a fault there, as on Linux.
static int reserve_low_memory() {
    int n = 0;
    for (uintptr_t a = 0x10000; a < 0x100000; a += 0x10000)
        n += VirtualAlloc((void*)a, 0x10000, MEM_RESERVE, PAGE_NOACCESS) != nullptr;
    return n;
}
static int g_low_reserved = reserve_low_memory();

int main(int argc, char** argv) {
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    g_exe_dir = slashes(std::string(exe).substr(0, std::string(exe).find_last_of("\\/")));
    lumen_log_open(g_exe_dir + "lumen-android.log");
    // The Android x86_64 ABI (game and NDK-built core) needs SSSE3, SSE4.1, SSE4.2 and POPCNT; without them the first
    // such instruction kills the process with 0xC000001D (tester 2026-12-08: popcnt in liblumen-core.so's constructors).
    __builtin_cpu_init();
    if (!__builtin_cpu_supports("ssse3") || !__builtin_cpu_supports("sse4.1") || !__builtin_cpu_supports("sse4.2") ||
        !__builtin_cpu_supports("popcnt")) {
        lumen_log("CPU lacks SSSE3/SSE4.1/SSE4.2/POPCNT, which the Android game needs; not starting");
        MessageBoxA(nullptr, "This processor is too old for the Android version of Minecraft (it needs SSE4.2 and POPCNT).\n\n"
                             "Try the Windows game type in the Lumen launcher instead.",
                    "Lumen", MB_OK | MB_ICONWARNING);
        return 52; // the launcher shows the same text for 52 (3 is already its Google sign-in code)
    }
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string a = argv[i];
        if (a == "--game-dir" || a == "-dg") g_game_dir = slashes(argv[i + 1]);
        else if (a == "--data-dir" || a == "-dd") g_data_dir = slashes(argv[i + 1]);
        else if (a == "--mod-dir") g_mod_dir += (g_mod_dir.empty() ? "" : ",") + slashes(argv[i + 1]); // repeatable, the core splits at ','
        else if (a == "--stage") g_stage = atoi(argv[i + 1]);
        else if (a == "--credentials-helper") _putenv_s("LUMEN_CREDENTIALS_HELPER", argv[i + 1]); // read by the guest core
        else if (a == "--webview-helper") _putenv_s("LUMEN_WEBVIEW_HELPER", argv[i + 1]);         // Xbox sign-in window (xal_webview_factory.cpp)
    }
    if (g_game_dir.empty()) { fprintf(stderr, "usage: lumen-android.exe --game-dir <dir> [--data-dir <dir>] [--mod-dir <dir>]... [--credentials-helper <exe>] [--webview-helper <exe>] [--stage 1|2|3|4]\n"); return 1; }
    if (g_data_dir.empty()) g_data_dir = g_exe_dir + "data/";
    CreateDirectoryA(g_data_dir.c_str(), nullptr);
    CreateDirectoryA((g_data_dir + "rootfs").c_str(), nullptr); // absolute Android paths (/proc, /sys, ...) live here
    g_lib_dir = g_game_dir + "lib/x86_64/";
    lumen_log("lumen-android start: game %s, data %s, mod %s, stage %d", g_game_dir.c_str(), g_data_dir.c_str(), g_mod_dir.c_str(), g_stage);
    MEMORY_BASIC_INFORMATION low{};
    VirtualQuery((void*)0x10040, &low, sizeof low);
    lumen_log("low memory: %d of 15 64-KiB blocks reserved; 0x10040 is %s", g_low_reserved, low.State == MEM_COMMIT ? "MAPPED (mod self-tests will see no fault)" : "not accessible");
    _set_fmode(_O_BINARY);
    SetCurrentDirectoryA(g_data_dir.c_str()); // never the game folder: nothing may be written there
    runtime_init();
    SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1"); // GLES through ANGLE (libEGL.dll/libGLESv2.dll), not WGL
    HANDLE t = CreateThread(nullptr, 64 << 20, guest_thread, nullptr, 0, nullptr); // 64 MiB, committed
    WaitForSingleObject(t, INFINITE);
    DWORD rc = 0;
    GetExitCodeThread(t, &rc);
    lumen_log("guest thread finished with %lu", rc);
    TerminateProcess(GetCurrentProcess(), rc); // like the Linux engine's _Exit: game threads may still run
    return (int)rc;
}
