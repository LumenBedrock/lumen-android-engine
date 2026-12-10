// bionic libc for the guest, implemented on the Windows CRT / Win32.
// Guest ABI facts: long = 64 bit, wchar_t = 32 bit, errno uses Linux numbers, struct layouts as in the NDK headers.
#include "common.h"
#include "fmt/guest_fmt.h"
#include "../../libc-shim/src/ctype_data.h"
#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>
#include <io.h>
#include <fcntl.h>
#include <direct.h>
#include <sys/stat.h>
#include <sys/utime.h>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <clocale>
#include <map>
#include <mutex>
#include <vector>
#include <mcpelauncher/linker.h>

std::string g_data_dir, g_game_dir;

// ---------------- errno ----------------
static thread_local int t_errno;
extern "C" int* lumen_guest_errno() { return &t_errno; }
int linux_errno(int e) {
    switch (e) {
    case EDEADLK: return 35; case ENAMETOOLONG: return 36; case ENOLCK: return 37; case ENOSYS: return 38;
    case ENOTEMPTY: return 39; case EILSEQ: return 84; case ETIMEDOUT: return 110; case EWOULDBLOCK: return 11;
    case EADDRINUSE: return 98; case ECONNREFUSED: return 111; case ECONNRESET: return 104; case EINPROGRESS: return 115;
    case ENOTSUP: return 95; case EOVERFLOW: return 75; case ENOTCONN: return 107;
    default: return e;
    }
}
void set_guest_errno_from_host(int e) { t_errno = linux_errno(e); }
static int fail(int linux_e) { t_errno = linux_e; return -1; }
static int fail_host() { t_errno = linux_errno(errno); return -1; }
static GAPI int* g___errno() { return &t_errno; }

// ---------------- paths ----------------
static std::wstring W(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}
static std::string U(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}
static bool g_log_paths = true;
std::string host_path(const char* p) {
    if (!p) return "";
    std::string s(p), r;
    auto starts = [&](const char* pre) { return s.compare(0, strlen(pre), pre) == 0; };
    if (s.size() >= 2 && s[1] == ':') r = s;                                   // already a Windows path
    else if (s.size() >= 3 && s[0] == '/' && s[2] == ':') r = s.substr(1);     // "/C:/..." from g_dladdr: a Windows path in POSIX form
    else if (starts("/data/data/com.mojang.minecraftpe")) r = g_data_dir + s.substr(strlen("/data/data/com.mojang.minecraftpe/") <= s.size() ? strlen("/data/data/com.mojang.minecraftpe/") : s.size());
    else if (starts("/data/data/")) r = g_data_dir + s.substr(11);
    else if (s[0] == '/') r = g_data_dir + "rootfs" + s;                     // other absolute Android paths live in a fake root
    else r = g_game_dir + "assets/" + s;                                    // relative reads: the game's assets (cwd is the data folder)
    static int logged;
    if (g_log_paths && logged < 300 && r != s) { logged++; lumen_log("path %s -> %s", p, r.c_str()); }
    return r;
}

// ---------------- memory (every block carries a header so free() works for aligned blocks too) ----------------
// magic: free/realloc/malloc_usable_size of a pointer that did not come from here (a host allocation, a double free that
// overwrote the header) is logged with its caller and leaked, instead of corrupting the Windows heap
struct MemHdr { size_t size; void* raw; uint64_t magic; uint64_t pad; };
static constexpr uint64_t kMemMagic = 0x4c554d454e4d454dull; // "LUMENMEM"
std::string lumen_describe(const void* addr); // win_runtime.cpp
static bool mem_ok(const void* p, const void* caller) {
    const MemHdr* h = (const MemHdr*)p - 1;
    if (h->magic == kMemMagic) return true;
    static LONG logged;
    if (InterlockedIncrement(&logged) <= 20)
        lumen_log("free/realloc of %p that is not a live guest block (header %llx), called from %s -- leaked, not freed", p,
                  (unsigned long long)h->magic, lumen_describe(caller).c_str());
    return false;
}
static void* mem_alloc(size_t n, size_t align) {
    if (align < 16) align = 16;
    void* raw = ::malloc(n + align + sizeof(MemHdr));
    if (!raw) { t_errno = 12; return nullptr; }
    uintptr_t p = ((uintptr_t)raw + sizeof(MemHdr) + align - 1) & ~(uintptr_t)(align - 1);
    MemHdr* h = (MemHdr*)p - 1;
    h->size = n;
    h->raw = raw;
    h->magic = kMemMagic;
    return (void*)p;
}
static GAPI void* g_malloc(size_t n) { return mem_alloc(n, 16); }
void* lumen_guest_malloc(size_t n) { return mem_alloc(n, 16); }
static void mem_free(void* p, const void* caller) {
    if (!p || !mem_ok(p, caller)) return;
    MemHdr* h = (MemHdr*)p - 1;
    h->magic = 0; // a second free of the same block is caught above
    ::free(h->raw);
}
static GAPI void g_free(void* p) { mem_free(p, __builtin_return_address(0)); }
static GAPI void* g_calloc(size_t a, size_t b) { void* p = mem_alloc(a * b, 16); if (p) memset(p, 0, a * b); return p; }
static GAPI void* g_realloc(void* p, size_t n) {
    if (!p) return mem_alloc(n, 16);
    if (!n) { mem_free(p, __builtin_return_address(0)); return nullptr; }
    if (!mem_ok(p, __builtin_return_address(0))) return mem_alloc(n, 16);
    size_t old = ((MemHdr*)p - 1)->size;
    if (n <= old && n > old / 2) return p;
    void* q = mem_alloc(n, 16);
    if (q) { memcpy(q, p, old < n ? old : n); mem_free(p, nullptr); }
    return q;
}
static GAPI int g_posix_memalign(void** out, size_t align, size_t n) { void* p = mem_alloc(n, align); if (!p) return 12; *out = p; return 0; }
static GAPI void* g_memalign(size_t align, size_t n) { return mem_alloc(n, align); }
static GAPI void* g_valloc(size_t n) { return mem_alloc(n, 4096); }
static GAPI size_t g_malloc_usable_size(const void* p) { return p ? ((const MemHdr*)p - 1)->size : 0; }
struct bionic_mallinfo { size_t f[10]; };
static GAPI bionic_mallinfo g_mallinfo() { return {}; }
static GAPI char* g_strdup(const char* s) { size_t n = strlen(s) + 1; char* d = (char*)mem_alloc(n, 16); if (d) memcpy(d, s, n); return d; }
static GAPI char* g_strndup(const char* s, size_t m) { size_t n = strnlen(s, m); char* d = (char*)mem_alloc(n + 1, 16); if (d) { memcpy(d, s, n); d[n] = 0; } return d; }

// ---------------- guest mmap family ----------------
enum { G_PROT_READ = 1, G_PROT_WRITE = 2, G_PROT_EXEC = 4, G_MAP_FIXED = 0x10, G_MAP_ANON = 0x20 };
static DWORD win_prot(int p) {
    if (p & G_PROT_EXEC) return (p & G_PROT_WRITE) ? PAGE_EXECUTE_READWRITE : (p & G_PROT_READ) ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    if (p & G_PROT_WRITE) return PAGE_READWRITE;
    if (p & G_PROT_READ) return PAGE_READONLY;
    return PAGE_NOACCESS;
}
static GAPI void* g_mmap(void* addr, size_t len, int prot, int flags, int fd, int64_t off) {
    void* p = nullptr;
    if (flags & G_MAP_FIXED) {
        MEMORY_BASIC_INFORMATION mbi;
        VirtualQuery(addr, &mbi, sizeof(mbi));
        p = (mbi.State == MEM_FREE) ? VirtualAlloc(addr, len, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)
                                    : VirtualAlloc(addr, len, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (p) memset(p, 0, len);
    } else {
        // PROT_NONE reservations stay uncommitted until mprotect, like address-space reservations on Linux
        p = prot == 0 ? VirtualAlloc(addr, len, MEM_RESERVE, PAGE_NOACCESS) : VirtualAlloc(addr, len, MEM_RESERVE | MEM_COMMIT, win_prot(prot | G_PROT_WRITE));
        if (!p && addr) p = prot == 0 ? VirtualAlloc(nullptr, len, MEM_RESERVE, PAGE_NOACCESS) : VirtualAlloc(nullptr, len, MEM_RESERVE | MEM_COMMIT, win_prot(prot | G_PROT_WRITE));
    }
    if (!p) { lumen_log("mmap(%p, %zu, %d, 0x%x, %d) failed: %lu", addr, len, prot, flags, fd, GetLastError()); t_errno = 12; return (void*)-1; }
    if (!(flags & G_MAP_ANON) && fd >= 0) {
        // shortcut: file mappings are private copies; MAP_SHARED write-back is not supported
        _lseeki64(fd, off, SEEK_SET);
        for (size_t done = 0; done < len;) { int r = _read(fd, (char*)p + done, (unsigned)std::min<size_t>(len - done, 1u << 30)); if (r <= 0) break; done += r; }
        if (!(prot & G_PROT_WRITE) && prot) { DWORD o; VirtualProtect(p, len, win_prot(prot), &o); }
    }
    return p;
}
static GAPI int g_munmap(void* addr, size_t len) {
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(addr, &mbi, sizeof(mbi)) && mbi.AllocationBase == addr && mbi.RegionSize >= len) {
        // whole reservation? release it, otherwise decommit (Windows cannot free part of a reservation)
        if (VirtualFree(addr, 0, MEM_RELEASE)) return 0;
    }
    VirtualFree(addr, len, MEM_DECOMMIT);
    return 0;
}
static GAPI int g_mprotect(void* addr, size_t len, int prot) {
    uint8_t* p = (uint8_t*)addr;
    uint8_t* end = p + len;
    while (p < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(p, &mbi, sizeof(mbi))) return fail(12);
        size_t n = std::min<size_t>((uint8_t*)mbi.BaseAddress + mbi.RegionSize - p, end - p);
        if (prot == 0) { DWORD o; if (mbi.State == MEM_COMMIT) VirtualProtect(p, n, PAGE_NOACCESS, &o); }
        else if (!VirtualAlloc(p, n, MEM_COMMIT, win_prot(prot))) { lumen_log("mprotect(%p,%zu,%d) failed: %lu", addr, len, prot, GetLastError()); return fail(12); }
        p += n;
    }
    if (prot & G_PROT_EXEC) {
        // code made executable at run time (pairip, JITs): rewrite its canary reads before it runs
        size_t n = patch_code_range((uint8_t*)addr, len);
        if (n) lumen_log("mprotect(+x) %p len %zu: canary sites patched %zu", addr, len, n);
    }
    return 0;
}
static GAPI int g_madvise(void*, size_t, int) { return 0; }
static GAPI void* g_mremap(void*, size_t, size_t, int, ...) { t_errno = 12; return (void*)-1; }

// ---------------- strings / stdlib ----------------
static GAPI long long g_atol(const char* s) { return atoll(s); }
static GAPI long long g_strtol(const char* s, char** e, int b) { errno = 0; long long r = strtoll(s, e, b); if (errno) set_guest_errno_from_host(errno); return r; }
static GAPI unsigned long long g_strtoul(const char* s, char** e, int b) { errno = 0; unsigned long long r = strtoull(s, e, b); if (errno) set_guest_errno_from_host(errno); return r; }
static GAPI double g_strtod(const char* s, char** e) { errno = 0; double r = strtod(s, e); if (errno) set_guest_errno_from_host(errno); return r; }
static GAPI float g_strtof(const char* s, char** e) { errno = 0; float r = strtof(s, e); if (errno) set_guest_errno_from_host(errno); return r; }
static GAPI __float128 g_strtold(const char* s, char** e) { return (__float128)__mingw_strtold(s, e); }
static GAPI long long g_strtoll_l(const char* s, char** e, int b, void*) { return g_strtol(s, e, b); }
static GAPI unsigned long long g_strtoull_l(const char* s, char** e, int b, void*) { return g_strtoul(s, e, b); }
static GAPI __float128 g_strtold_l(const char* s, char** e, void*) { return (__float128)__mingw_strtold(s, e); }
static GAPI __float128 g_frexpl(__float128 v, int* e) { return (__float128)frexpl((long double)v, e); }
static GAPI __float128 g_ldexpl(__float128 v, int e) { return (__float128)ldexpl((long double)v, e); }
static GAPI double g_strtod_l(const char* s, char** e, void*) { return g_strtod(s, e); }
static GAPI float g_strtof_l(const char* s, char** e, void*) { return g_strtof(s, e); }
static GAPI long long g_labs(long long v) { return v < 0 ? -v : v; }
struct ldiv64 { long long quot, rem; };
static GAPI ldiv64 g_ldiv(long long a, long long b) { return {a / b, a % b}; }
static GAPI char* g_strerror(int e) { static thread_local char b[64]; snprintf(b, sizeof b, "%s", strerror(e)); return b; }
static GAPI int g_strerror_r(int e, char* b, size_t n) { snprintf(b, n, "%s", strerror(e)); return 0; }
static GAPI int g_strcasecmp(const char* a, const char* b) { return _stricmp(a, b); }
static GAPI int g_strncasecmp(const char* a, const char* b, size_t n) { return _strnicmp(a, b, n); }
static GAPI char* g_strtok_r(char* s, const char* d, char** save) { return strtok_s(s, d, save); }
static GAPI void* g_memmem(const void* h, size_t hl, const void* n, size_t nl) {
    if (!nl) return (void*)h;
    for (const char* p = (const char*)h; hl >= nl; p++, hl--) if (!memcmp(p, n, nl)) return (void*)p;
    return nullptr;
}
static GAPI void* g_memrchr(const void* s, int c, size_t n) { const unsigned char* p = (const unsigned char*)s + n; while (n--) if (*--p == (unsigned char)c) return (void*)p; return nullptr; }
static GAPI char* g_strsep(char** sp, const char* d) { char* s = *sp; if (!s) return nullptr; char* e = s + strcspn(s, d); if (*e) { *e = 0; *sp = e + 1; } else *sp = nullptr; return s; }
static GAPI char* g_stpcpy(char* d, const char* s) { size_t n = strlen(s); memcpy(d, s, n + 1); return d + n; }
extern "C" size_t strlcpy(char*, const char*, size_t);
extern "C" size_t strlcat(char*, const char*, size_t);
static GAPI void* g_memcpy_chk(void* d, const void* s, size_t n, size_t) { return memcpy(d, s, n); }
static GAPI void* g_memmove_chk(void* d, const void* s, size_t n, size_t) { return memmove(d, s, n); }
static GAPI void* g_memset_chk(void* d, int c, size_t n, size_t) { return memset(d, c, n); }
static GAPI size_t g_strlen_chk(const char* s, size_t) { return strlen(s); }
static GAPI char* g_strcpy_chk(char* d, const char* s, size_t) { return strcpy(d, s); }
static GAPI char* g_strcat_chk(char* d, const char* s, size_t) { return strcat(d, s); }
static GAPI char* g_strncpy_chk(char* d, const char* s, size_t n, size_t) { return strncpy(d, s, n); }
static GAPI char* g_strncpy_chk2(char* d, const char* s, size_t n, size_t, size_t) { return strncpy(d, s, n); }
static GAPI char* g_strncat_chk(char* d, const char* s, size_t n, size_t) { return strncat(d, s, n); }
static GAPI char* g_strchr_chk(const char* s, int c, size_t) { return (char*)strchr(s, c); }
static GAPI char* g_strrchr_chk(const char* s, int c, size_t) { return (char*)strrchr(s, c); }
static GAPI size_t g_strlcpy_chk(char* d, const char* s, size_t n, size_t) { return strlcpy(d, s, n); }
static GAPI size_t g_strlcat_chk(char* d, const char* s, size_t n, size_t) { return strlcat(d, s, n); }

// bionic RAND_MAX is 0x7fffffff, Windows' is 0x7fff
static unsigned long long g_rand_state = 1;
static GAPI int g_rand() { g_rand_state = g_rand_state * 6364136223846793005ULL + 1442695040888963407ULL; return (int)(g_rand_state >> 33); }
static GAPI void g_srand(unsigned s) { g_rand_state = s; }
static GAPI long long g_random() { return g_rand(); }
static GAPI void g_srandom(unsigned s) { g_rand_state = s; }
static GAPI int g_rand_r(unsigned* s) { *s = *s * 1103515245 + 12345; return (int)((*s >> 1) & 0x7fffffff); }
static GAPI void g_arc4random_buf(void* b, size_t n) { BCryptGenRandom(nullptr, (PUCHAR)b, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG); }
static GAPI uint32_t g_arc4random() { uint32_t v; g_arc4random_buf(&v, 4); return v; }
static GAPI uint32_t g_arc4random_uniform(uint32_t ub) { return ub ? g_arc4random() % ub : 0; }
static GAPI int g_getentropy(void* b, size_t n) { g_arc4random_buf(b, n); return 0; }
static GAPI long long g_getrandom(void* b, size_t n, unsigned) { g_arc4random_buf(b, n); return (long long)n; }

typedef GAPI int (*guest_cmp)(const void*, const void*);
static int host_cmp_ctx(void* ctx, const void* a, const void* b) { return ((guest_cmp)ctx)(a, b); }
static GAPI void g_qsort(void* base, size_t n, size_t sz, guest_cmp cmp) { qsort_s(base, n, sz, host_cmp_ctx, (void*)cmp); }
static GAPI void* g_bsearch(const void* key, const void* base, size_t n, size_t sz, guest_cmp cmp) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        const void* e = (const char*)base + mid * sz;
        int c = cmp(key, e);
        if (!c) return (void*)e;
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return nullptr;
}

static GAPI char* g_getenv(const char* n) { return getenv(n); }
static GAPI int g_setenv(const char* n, const char* v, int ow) { if (!ow && getenv(n)) return 0; return _putenv_s(n, v) ? fail(22) : 0; }
static GAPI int g_unsetenv(const char* n) { _putenv_s(n, ""); return 0; }

// atexit handlers registered by the guest run on exit()
typedef GAPI void (*guest_dtor)(void*);
struct AtExit { guest_dtor fn; void* arg; void* dso; };
static std::vector<AtExit> g_atexit;
static std::mutex g_atexit_mx;
static GAPI int g_cxa_atexit(guest_dtor fn, void* arg, void* dso) { std::lock_guard<std::mutex> l(g_atexit_mx); g_atexit.push_back({fn, arg, dso}); return 0; }
static GAPI void g_cxa_finalize(void*) {}
static GAPI int g_cxa_thread_atexit_impl(guest_dtor, void*, void*) { return 0; } // shortcut: thread_local destructors never run, fine until threads exit a lot
static GAPI int g_atexit_fn(GAPI void (*fn)()) { return g_cxa_atexit((guest_dtor)fn, nullptr, nullptr); }
[[noreturn]] static GAPI void g_exit(int code) {
    lumen_log("guest exit(%d) from %p", code, __builtin_return_address(0));
    ExitProcess(code);
}
[[noreturn]] static GAPI void g__exit(int code) {
    // _exit/_Exit run no exit handlers; ExitProcess would (DLL detach, CRT atexit) and hung on window close with audio running
    lumen_log("guest _exit(%d) from %p", code, __builtin_return_address(0));
    TerminateProcess(GetCurrentProcess(), code);
    __builtin_unreachable();
}
[[noreturn]] static GAPI void g_abort() {
    void* ra = __builtin_return_address(0);
    Dl_info i{};
    linker::dladdr(ra, &i);
    lumen_log("LAST: guest abort() called from %s+0x%llx", i.dli_fname ? i.dli_fname : "?", (unsigned long long)((uintptr_t)ra - (uintptr_t)i.dli_fbase));
    if (const char* hold = getenv("LUMEN_ABORT_HOLD_MS")) Sleep(atoi(hold)); // keeps the last frame on screen for a screenshot
    TerminateProcess(GetCurrentProcess(), 134); // ExitProcess can hang on locks other guest threads hold
}
static GAPI void g_android_set_abort_message(const char* m) { lumen_log("android_set_abort_message: %s", m); }
[[noreturn]] static GAPI void g_assert2(const char* file, int line, const char* fn, const char* msg) {
    lumen_log("LAST: guest assert failed %s:%d %s: %s", file, line, fn, msg);
    TerminateProcess(GetCurrentProcess(), 134); // ExitProcess can hang on locks other guest threads hold
}
[[noreturn]] static GAPI void g_stack_chk_fail() {
    void* ra = __builtin_return_address(0);
    Dl_info i{};
    linker::dladdr(ra, &i);
    lumen_log("LAST: stack canary mismatch (__stack_chk_fail) in %s+0x%llx", i.dli_fname ? i.dli_fname : "?", (unsigned long long)((uintptr_t)ra - (uintptr_t)i.dli_fbase));
    TerminateProcess(GetCurrentProcess(), 134); // ExitProcess can hang on locks other guest threads hold
}

// ---------------- auxv / sysconf / ids ----------------
static uint8_t g_at_random[16];
static GAPI unsigned long long g_getauxval(unsigned long long type) {
    switch (type) {
    case 6: return 4096;                           // AT_PAGESZ
    case 25: return (uintptr_t)g_at_random;        // AT_RANDOM
    case 16: case 26: case 23: return 0;           // AT_HWCAP, AT_HWCAP2, AT_SECURE
    case 17: return 100;                           // AT_CLKTCK
    }
    t_errno = 2;
    return 0;
}
static GAPI long long g_sysconf(int n) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    MEMORYSTATUSEX ms{sizeof(ms)};
    switch (n) {
    case 0x27: case 0x28: return 4096;
    case 0x60: case 0x61: return si.dwNumberOfProcessors;
    case 0x62: GlobalMemoryStatusEx(&ms); return ms.ullTotalPhys / 4096;
    case 0x63: GlobalMemoryStatusEx(&ms); return ms.ullAvailPhys / 4096;
    case 0x06: return 100;
    case 0x0b: return 1024;
    case 0x00: return 2097152;
    case 0x26: return 1024;
    case 0x48: return 1024;
    case 0x94: return 64;
    }
    lumen_log("sysconf(0x%x) unknown -> -1", n);
    return fail(22);
}
static GAPI int g_getpagesize() { return 4096; }
static GAPI int g_getpid() { return (int)GetCurrentProcessId(); }
static GAPI int g_getppid() { return 1; }
static GAPI int g_gettid() { return (int)GetCurrentThreadId(); }
static GAPI unsigned g_getuid() { return 10123; }
struct g_timespec { int64_t tv_sec, tv_nsec; };
static GAPI int g_clock_gettime(int clk, g_timespec* ts);
static GAPI long long g_syscall(long long nr, long long a, long long b, long long c, long long d, long long e, long long f) {
    switch (nr) {
    case 186: return GetCurrentThreadId();               // gettid
    case 39: return GetCurrentProcessId();               // getpid
    case 318: g_arc4random_buf((void*)a, (size_t)b); return b; // getrandom
    case 202: {                                          // futex: libc++abi guards, the game's libc++ and its absl (webrtc) wait/wake on it
        int op = (int)b & 0x7f;
        if (op == 0 || op == 9) {                        // FUTEX_WAIT(_BITSET)
            int expect = (int)c;
            if (*(volatile int*)a != expect) return fail(11);
            const int64_t* ts = (const int64_t*)d;   // struct timespec {sec, nsec}
            DWORD ms = INFINITE;
            if (ts) {
                int64_t ns = ts[0] * 1000000000LL + ts[1];
                // FUTEX_WAIT_BITSET takes an absolute time: CLOCK_REALTIME with FUTEX_CLOCK_REALTIME (0x100), else MONOTONIC
                if (op == 9) { g_timespec now; g_clock_gettime(b & 0x100 ? 0 : 1, &now); ns -= now.tv_sec * 1000000000LL + now.tv_nsec; }
                ms = (DWORD)std::min<int64_t>(std::max<int64_t>((ns + 999999) / 1000000, 0), 0x7ffffffe);
            }
            if (!WaitOnAddress((void*)a, &expect, 4, ms)) return fail(110);
            return 0;
        }
        if (op == 1 || op == 10) { if (c == 1) WakeByAddressSingle((void*)a); else WakeByAddressAll((void*)a); return c; } // FUTEX_WAKE(_BITSET)
        break;
    }
    }
    static int logged;
    if (logged++ < 50) lumen_log("libc syscall(%lld, 0x%llx, 0x%llx, 0x%llx) -> ENOSYS", nr, a, b, c);
    (void)d; (void)e; (void)f;
    return fail(38);
}
struct bionic_utsname { char sysname[65], nodename[65], release[65], version[65], machine[65], domainname[65]; };
static GAPI int g_uname(bionic_utsname* u) {
    memset(u, 0, sizeof(*u));
    strcpy(u->sysname, "Linux"); strcpy(u->nodename, "localhost"); strcpy(u->release, "5.15.0");
    strcpy(u->version, "#1 SMP"); strcpy(u->machine, "x86_64"); strcpy(u->domainname, "(none)");
    return 0;
}
static GAPI int g_gethostname(char* b, size_t n) { strncpy(b, "localhost", n); return 0; }
struct bionic_rlimit { uint64_t cur, max; };
static GAPI int g_getrlimit(int, bionic_rlimit* r) { r->cur = r->max = ~0ULL; return 0; }
static GAPI int g_zero_ret() { return 0; }
static GAPI int g_getrusage(int, void* r) { memset(r, 0, 144); return 0; }
static GAPI int g_sched_yield() { SwitchToThread(); return 0; }
static GAPI int g_sched_getaffinity(int, size_t sz, uint8_t* set) {
    SYSTEM_INFO si; GetSystemInfo(&si);
    memset(set, 0, sz);
    for (unsigned i = 0; i < si.dwNumberOfProcessors && i / 8 < sz; i++) set[i / 8] |= 1 << (i % 8);
    return 0;
}
static GAPI int g_sched_prio_max(int) { return 99; }

// ---------------- time ----------------
struct g_timeval { int64_t tv_sec, tv_usec; };
static GAPI int g_clock_gettime(int clk, g_timespec* ts) {
    if (clk == 0 || clk == 5 || clk == 8) {   // REALTIME(_COARSE), REALTIME_ALARM
        FILETIME ft; GetSystemTimePreciseAsFileTime(&ft);
        uint64_t t = ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) - 116444736000000000ULL;
        ts->tv_sec = t / 10000000; ts->tv_nsec = (t % 10000000) * 100;
    } else if (clk == 2 || clk == 3) {          // PROCESS/THREAD_CPUTIME
        FILETIME a, b, k, u;
        if (clk == 2) GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u); else GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u);
        uint64_t t = ((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime);
        ts->tv_sec = t / 10000000; ts->tv_nsec = (t % 10000000) * 100;
    } else {                                    // MONOTONIC, MONOTONIC_RAW/COARSE, BOOTTIME
        static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
        LARGE_INTEGER c; QueryPerformanceCounter(&c);
        ts->tv_sec = c.QuadPart / f.QuadPart; ts->tv_nsec = (c.QuadPart % f.QuadPart) * 1000000000LL / f.QuadPart;
    }
    return 0;
}
static GAPI int g_clock_getres(int, g_timespec* ts) { if (ts) { ts->tv_sec = 0; ts->tv_nsec = 100; } return 0; }
static GAPI int g_gettimeofday(g_timeval* tv, void*) { g_timespec ts; g_clock_gettime(0, &ts); if (tv) { tv->tv_sec = ts.tv_sec; tv->tv_usec = ts.tv_nsec / 1000; } return 0; }
static GAPI int64_t g_time(int64_t* t) { g_timespec ts; g_clock_gettime(0, &ts); if (t) *t = ts.tv_sec; return ts.tv_sec; }
static GAPI long long g_clock() { return clock() * (1000000 / CLOCKS_PER_SEC); }
static void sleep_ns(int64_t ns) {
    if (ns <= 0) { SwitchToThread(); return; }
    static HANDLE (WINAPI *create)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD) = CreateWaitableTimerExW;
    thread_local HANDLE timer = create(nullptr, nullptr, 0x2 /*CREATE_WAITABLE_TIMER_HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
    if (!timer) { Sleep((DWORD)((ns + 999999) / 1000000)); return; }
    LARGE_INTEGER due; due.QuadPart = -(ns / 100 ? ns / 100 : 1);
    SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
    WaitForSingleObject(timer, INFINITE);
}
static GAPI int g_nanosleep(const g_timespec* req, g_timespec* rem) { sleep_ns(req->tv_sec * 1000000000LL + req->tv_nsec); if (rem) rem->tv_sec = rem->tv_nsec = 0; return 0; }
static GAPI int g_usleep(unsigned us) { sleep_ns((int64_t)us * 1000); return 0; }
static GAPI unsigned g_sleep(unsigned s) { Sleep(s * 1000); return 0; }
struct g_tm { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst; int64_t tm_gmtoff; const char* tm_zone; };
static void to_g_tm(const struct tm* h, g_tm* g, bool utc) {
    g->tm_sec = h->tm_sec; g->tm_min = h->tm_min; g->tm_hour = h->tm_hour; g->tm_mday = h->tm_mday; g->tm_mon = h->tm_mon;
    g->tm_year = h->tm_year; g->tm_wday = h->tm_wday; g->tm_yday = h->tm_yday; g->tm_isdst = h->tm_isdst;
    long tz = 0; _get_timezone(&tz);
    g->tm_gmtoff = utc ? 0 : -(int64_t)tz + (h->tm_isdst > 0 ? 3600 : 0);
    g->tm_zone = utc ? "UTC" : "LOC";
}
static struct tm to_h_tm(const g_tm* g) {
    struct tm h{};
    h.tm_sec = g->tm_sec; h.tm_min = g->tm_min; h.tm_hour = g->tm_hour; h.tm_mday = g->tm_mday; h.tm_mon = g->tm_mon;
    h.tm_year = g->tm_year; h.tm_wday = g->tm_wday; h.tm_yday = g->tm_yday; h.tm_isdst = g->tm_isdst;
    return h;
}
static GAPI g_tm* g_localtime_r(const int64_t* t, g_tm* out) { struct tm h; __time64_t v = *t; if (_localtime64_s(&h, &v)) return nullptr; to_g_tm(&h, out, false); return out; }
static GAPI g_tm* g_gmtime_r(const int64_t* t, g_tm* out) { struct tm h; __time64_t v = *t; if (_gmtime64_s(&h, &v)) return nullptr; to_g_tm(&h, out, true); return out; }
static GAPI g_tm* g_localtime(const int64_t* t) { static thread_local g_tm r; return g_localtime_r(t, &r); }
static GAPI g_tm* g_gmtime(const int64_t* t) { static thread_local g_tm r; return g_gmtime_r(t, &r); }
static GAPI int64_t g_mktime(g_tm* g) { struct tm h = to_h_tm(g); int64_t r = _mktime64(&h); to_g_tm(&h, g, false); return r; }
static GAPI int64_t g_timegm(g_tm* g) { struct tm h = to_h_tm(g); return _mkgmtime64(&h); }
static GAPI size_t g_strftime(char* b, size_t n, const char* f, const g_tm* g) { struct tm h = to_h_tm(g); return strftime(b, n, f, &h); }
static GAPI size_t g_strftime_l(char* b, size_t n, const char* f, const g_tm* g, void*) { return g_strftime(b, n, f, g); }
static GAPI double g_difftime(int64_t a, int64_t b) { return (double)(a - b); }
static GAPI void g_tzset() { _tzset(); }
static GAPI char* g_strptime(const char*, const char*, g_tm*) { return nullptr; } // shortcut: unsupported, add when the game needs date parsing

// ---------------- stdio ----------------
static char g_sF[3 * 152];   // bionic FILE is 152 bytes; only the addresses matter
static void* g_stdin_p = g_sF, *g_stdout_p = g_sF + 152, *g_stderr_p = g_sF + 304;
extern "C" FILE* lumen_host_file(void* f) {
    if (f == g_sF) return stdin;
    if (f == g_sF + 152) return stdout;
    if (f == g_sF + 304) return stderr;
    return (FILE*)f;
}
#define HF(f) lumen_host_file(f)
static std::string fmode(const char* m) { std::string r; for (; *m; m++) if (*m != 'e' && *m != 'b') r += *m; return r + "b"; }
static bool rel_write(const char* p, bool write) { return write && p && p[0] && p[0] != '/' && !(p[1] == ':'); }
static GAPI void* g_fopen(const char* p, const char* m) {
    if (p && !strcmp(p, "/dev/null")) return _wfopen(L"NUL", W(fmode(m)).c_str());
    if (p && (!strcmp(p, "/dev/urandom") || !strcmp(p, "/dev/random"))) {
        // shortcut: 64 KiB of fresh random bytes per open, enough for seeds/UUIDs
        FILE* f = tmpfile();
        static uint8_t buf[65536];
        g_arc4random_buf(buf, sizeof buf);
        if (f) { fwrite(buf, 1, sizeof buf, f); rewind(f); }
        return f;
    }
    if (p && !strcmp(p, "/proc/self/status")) {
        PROCESS_MEMORY_COUNTERS_EX pm{};
        pm.cb = sizeof pm;
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
        FILE* f = tmpfile();
        if (f) {
            fprintf(f, "Name:\tminecraftpe\nState:\tR (running)\nTgid:\t%lu\nPid:\t%lu\nPPid:\t1\nTracerPid:\t0\n"
                       "VmPeak:\t%llu kB\nVmSize:\t%llu kB\nVmHWM:\t%llu kB\nVmRSS:\t%llu kB\nThreads:\t1\n",
                    GetCurrentProcessId(), GetCurrentProcessId(), (unsigned long long)pm.PeakPagefileUsage / 1024,
                    (unsigned long long)pm.PrivateUsage / 1024, (unsigned long long)pm.PeakWorkingSetSize / 1024, (unsigned long long)pm.WorkingSetSize / 1024);
            rewind(f);
        }
        return f;
    }
    std::string hp = rel_write(p, strpbrk(m, "wa+") != nullptr) ? g_data_dir + p : host_path(p);
    FILE* f = _wfopen(W(hp).c_str(), W(fmode(m)).c_str());
    if (!f) {
        DWORD a = GetFileAttributesW(W(hp).c_str());
        t_errno = (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ? 21 : linux_errno(errno); // EISDIR like Linux
        lumen_log("fopen %s (%s) failed errno %d", p, m, t_errno);
    }
    return f;
}
static GAPI void* g_fdopen(int fd, const char* m) { return _fdopen(fd, fmode(m).c_str()); }
static GAPI void* g_freopen(const char* p, const char* m, void* f) { return p ? _wfreopen(W(host_path(p)).c_str(), W(fmode(m)).c_str(), HF(f)) : HF(f); }
static GAPI int g_fclose(void* f) { return fclose(HF(f)); }
static GAPI size_t g_fread(void* b, size_t s, size_t n, void* f) { return fread(b, s, n, HF(f)); }
static GAPI size_t g_fwrite(const void* b, size_t s, size_t n, void* f) { return fwrite(b, s, n, HF(f)); }
static GAPI char* g_fgets(char* b, int n, void* f) { return fgets(b, n, HF(f)); }
static GAPI char* g_fgets_chk(char* b, int n, void* f, size_t) { return fgets(b, n, HF(f)); }
static GAPI int g_fputs(const char* s, void* f) { return fputs(s, HF(f)); }
static GAPI int g_puts(const char* s) { return puts(s); }
static GAPI int g_fputc(int c, void* f) { return fputc(c, HF(f)); }
static GAPI int g_putchar(int c) { return putchar(c); }
static GAPI int g_fgetc(void* f) { return fgetc(HF(f)); }
static GAPI int g_ungetc(int c, void* f) { return ungetc(c, HF(f)); }
static GAPI int g_fflush(void* f) { return fflush(f ? HF(f) : nullptr); }
static GAPI int g_fseeko(void* f, int64_t o, int w) { return _fseeki64(HF(f), o, w); }
static GAPI int64_t g_ftello(void* f) { return _ftelli64(HF(f)); }
static GAPI void g_rewind(void* f) { rewind(HF(f)); }
static GAPI int g_feof(void* f) { return feof(HF(f)); }
static GAPI int g_ferror(void* f) { return ferror(HF(f)); }
static GAPI void g_clearerr(void* f) { clearerr(HF(f)); }
static GAPI int g_fileno(void* f) { return _fileno(HF(f)); }
static GAPI int g_setvbuf(void* f, char* b, int mode, size_t n) { return setvbuf(HF(f), b, mode == 1 ? _IOLBF : mode == 2 ? _IONBF : _IOFBF, n ? n : 4096); }
static GAPI void g_setbuf(void* f, char* b) { setbuf(HF(f), b); }
static GAPI void g_perror(const char* s) { lumen_log("guest perror: %s: errno %d", s ? s : "", t_errno); }
static GAPI void* g_tmpfile() { return tmpfile(); }
static GAPI void g_flockfile(void* f) { _lock_file(HF(f)); }
static GAPI void g_funlockfile(void* f) { _unlock_file(HF(f)); }
static GAPI int64_t g_getdelim(char** line, size_t* n, int delim, void* fp) {
    FILE* f = HF(fp);
    size_t len = 0;
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (!*line || len + 2 > *n) { size_t nn = *n ? *n * 2 : 128; char* p = (char*)g_realloc(*line, nn); if (!p) return -1; *line = p; *n = nn; }
        (*line)[len++] = (char)c;
        if (c == delim) break;
    }
    if (!len) return -1;
    (*line)[len] = 0;
    return (int64_t)len;
}
static GAPI int64_t g_getline(char** l, size_t* n, void* f) { return g_getdelim(l, n, '\n', f); }
static GAPI void* g_popen(const char*, const char*) { t_errno = 38; return nullptr; }

// ---------------- file descriptors ----------------
// directories cannot be _open()ed on Windows: such fds point at NUL and remember the path
static std::map<int, std::string> g_dir_fds;
static std::mutex g_fd_mx;
enum { L_O_WRONLY = 1, L_O_RDWR = 2, L_O_CREAT = 0100, L_O_EXCL = 0200, L_O_TRUNC = 01000, L_O_APPEND = 02000, L_O_DIRECTORY = 0200000 };
static int open_host(const std::string& hp, int fl, int mode) {
    DWORD attr = GetFileAttributesW(W(hp).c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        int fd = _wopen(L"NUL", _O_RDONLY | _O_BINARY);
        if (fd >= 0) { std::lock_guard<std::mutex> l(g_fd_mx); g_dir_fds[fd] = hp; }
        return fd;
    }
    if (fl & L_O_DIRECTORY) return fail(20);
    int w = _O_BINARY | _O_NOINHERIT;
    w |= (fl & 3) == L_O_WRONLY ? _O_WRONLY : (fl & 3) == L_O_RDWR ? _O_RDWR : _O_RDONLY;
    if (fl & L_O_CREAT) w |= _O_CREAT;
    if (fl & L_O_EXCL) w |= _O_EXCL;
    if (fl & L_O_TRUNC) w |= _O_TRUNC;
    if (fl & L_O_APPEND) w |= _O_APPEND;
    int fd = _wopen(W(hp).c_str(), w, (mode & 0200) ? _S_IREAD | _S_IWRITE : _S_IREAD);
    if (fd < 0) return fail_host();
    return fd;
}
// /dev/urandom and /dev/random: fds on NUL whose reads are filled from the system RNG
static std::map<int, bool> g_random_fds;
static int open_special(const char* p) {
    if (!p || strncmp(p, "/dev/", 5)) return -2;
    bool rnd = !strcmp(p, "/dev/urandom") || !strcmp(p, "/dev/random");
    if (!rnd && strcmp(p, "/dev/null")) return -2;
    int fd = _wopen(L"NUL", _O_RDWR | _O_BINARY);
    if (fd >= 0 && rnd) { std::lock_guard<std::mutex> l(g_fd_mx); g_random_fds[fd] = true; }
    return fd;
}
static GAPI int g_open(const char* p, int fl, int mode) { int s = open_special(p); return s != -2 ? s : open_host(rel_write(p, fl & 3) ? g_data_dir + p : host_path(p), fl, mode); }
static GAPI int g_open_2(const char* p, int fl) { int s = open_special(p); return s != -2 ? s : open_host(host_path(p), fl, 0); }
static std::string dirfd_path(int dirfd) {
    std::lock_guard<std::mutex> l(g_fd_mx);
    auto it = g_dir_fds.find(dirfd);
    return it == g_dir_fds.end() ? "" : it->second + "/";
}
static std::string at_path(int dirfd, const char* p) {
    if (dirfd == -100 || p[0] == '/' || (p[0] && p[1] == ':')) return host_path(p);
    return dirfd_path(dirfd) + p;
}
static GAPI int g_openat(int dirfd, const char* p, int fl, int mode) { int s = open_special(p); return s != -2 ? s : open_host(at_path(dirfd, p), fl, mode); }
static GAPI int g_close(int fd) { { std::lock_guard<std::mutex> l(g_fd_mx); g_dir_fds.erase(fd); g_random_fds.erase(fd); } net_close(fd); return _close(fd) ? fail_host() : 0; }
static GAPI int64_t g_read(int fd, void* b, size_t n) {
    if (net_is_socket(fd)) return net_rw(fd, b, n, false);
    { std::lock_guard<std::mutex> l(g_fd_mx); if (g_random_fds.count(fd)) { BCryptGenRandom(nullptr, (PUCHAR)b, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG); return (int64_t)n; } } int r = _read(fd, b, (unsigned)std::min<size_t>(n, 1u << 30)); return r < 0 ? fail_host() : r; }
static GAPI int64_t g_read_chk(int fd, void* b, size_t n, size_t) { return g_read(fd, b, n); }
static GAPI int64_t g_write(int fd, const void* b, size_t n) { if (net_is_socket(fd)) return net_rw(fd, (void*)b, n, true); int r = _write(fd, b, (unsigned)std::min<size_t>(n, 1u << 30)); return r < 0 ? fail_host() : r; }
static GAPI int64_t g_lseek(int fd, int64_t o, int w) { int64_t r = _lseeki64(fd, o, w); return r < 0 ? fail_host() : r; }
static GAPI int64_t g_pread(int fd, void* b, size_t n, int64_t off) { int64_t cur = _telli64(fd); _lseeki64(fd, off, SEEK_SET); int64_t r = g_read(fd, b, n); _lseeki64(fd, cur, SEEK_SET); return r; }
static GAPI int64_t g_pread_chk(int fd, void* b, size_t n, int64_t off, size_t) { return g_pread(fd, b, n, off); }
static GAPI int64_t g_pwrite(int fd, const void* b, size_t n, int64_t off) { int64_t cur = _telli64(fd); _lseeki64(fd, off, SEEK_SET); int64_t r = g_write(fd, b, n); _lseeki64(fd, cur, SEEK_SET); return r; }
static GAPI int g_dup(int fd) { int r = _dup(fd); if (r >= 0) net_dup(fd, r); return r < 0 ? fail_host() : r; }
static GAPI int g_dup2(int a, int b) { if (a == b) return b; net_close(b); if (_dup2(a, b)) return fail_host(); net_dup(a, b); return b; }
static GAPI int g_pipe(int* fds) { return _pipe(fds, 65536, _O_BINARY) ? fail_host() : 0; }
static GAPI int g_isatty(int fd) { return _isatty(fd); }
static GAPI int g_fsync(int fd) { return _commit(fd); }
static GAPI int g_ftruncate(int fd, int64_t n) { return _chsize_s(fd, n) ? fail_host() : 0; }
static GAPI int g_fcntl(int fd, int cmd, long long arg) { if (net_is_socket(fd)) return net_fcntl(fd, cmd, arg); return cmd == 1 /*F_GETFD*/ || cmd == 3 /*F_GETFL*/ ? 2 : 0; }

struct g_stat {
    uint64_t st_dev, st_ino, st_nlink;
    uint32_t st_mode, st_uid, st_gid, pad0;
    uint64_t st_rdev;
    int64_t st_size, st_blksize, st_blocks;
    g_timespec st_atim, st_mtim, st_ctim;
    int64_t unused[3];
};
static_assert(sizeof(g_stat) == 144, "bionic x86_64 struct stat");
static void fill_stat(const struct _stat64& h, g_stat* s) {
    memset(s, 0, sizeof(*s));
    uint32_t perm = h.st_mode & 0700;
    s->st_mode = (h.st_mode & 0170000) | perm | (perm >> 3) | (perm >> 6);
    s->st_size = h.st_size; s->st_nlink = 1; s->st_blksize = 4096; s->st_blocks = (h.st_size + 511) / 512;
    s->st_uid = s->st_gid = 10123; s->st_ino = 1; s->st_dev = h.st_dev;
    s->st_atim.tv_sec = h.st_atime; s->st_mtim.tv_sec = h.st_mtime; s->st_ctim.tv_sec = h.st_ctime;
}
static int stat_host(const std::string& hp, g_stat* s) {
    struct _stat64 h;
    std::wstring w = W(hp);
    while (w.size() > 3 && (w.back() == L'/' || w.back() == L'\\')) w.pop_back(); // _wstat64 rejects trailing slashes
    if (_wstat64(w.c_str(), &h)) return fail_host();
    fill_stat(h, s);
    return 0;
}
static GAPI int g_stat_fn(const char* p, g_stat* s) { return stat_host(host_path(p), s); }
static GAPI int g_fstatat(int dirfd, const char* p, g_stat* s, int) { return stat_host(at_path(dirfd, p), s); }
static GAPI int g_fstat(int fd, g_stat* s) {
    if (net_is_socket(fd)) { memset(s, 0, sizeof(*s)); s->st_mode = 0140777; s->st_nlink = 1; return 0; } // S_IFSOCK
    std::string dp = dirfd_path(fd);
    if (!dp.empty()) return stat_host(dp, s);
    struct _stat64 h;
    if (_fstat64(fd, &h)) return fail_host();
    fill_stat(h, s);
    return 0;
}
static GAPI int g_access(const char* p, int mode) { return _waccess(W(host_path(p)).c_str(), mode & 6) ? fail_host() : 0; }
static GAPI int g_faccessat(int dirfd, const char* p, int mode, int) { return _waccess(W(at_path(dirfd, p)).c_str(), mode & 6) ? fail_host() : 0; }
static GAPI int g_mkdir(const char* p, unsigned) { return _wmkdir(W(host_path(p)).c_str()) ? fail_host() : 0; }
static GAPI int g_mkdirat(int dirfd, const char* p, unsigned) { return _wmkdir(W(at_path(dirfd, p)).c_str()) ? fail_host() : 0; }
static GAPI int g_rmdir(const char* p) { return _wrmdir(W(host_path(p)).c_str()) ? fail_host() : 0; }
static GAPI int g_unlink(const char* p) { return _wunlink(W(host_path(p)).c_str()) ? fail_host() : 0; }
static GAPI int g_unlinkat(int dirfd, const char* p, int fl) { std::wstring w = W(at_path(dirfd, p)); return ((fl & 0x200) ? _wrmdir(w.c_str()) : _wunlink(w.c_str())) ? fail_host() : 0; }
static GAPI int g_remove(const char* p) { std::wstring w = W(host_path(p)); return (_wunlink(w.c_str()) && _wrmdir(w.c_str())) ? fail_host() : 0; }
static GAPI int g_rename(const char* a, const char* b) {
    if (MoveFileExW(W(host_path(a)).c_str(), W(host_path(b)).c_str(), MOVEFILE_REPLACE_EXISTING)) { lumen_log("rename %s -> %s", a, b); return 0; }
    lumen_log("rename %s -> %s failed, win error %lu", a, b, GetLastError());
    return fail(2);
}
static GAPI int g_link_eperm(const char* a, const char* b) { lumen_log("link/symlink %s -> %s: EPERM", a, b); return fail(1); }
static GAPI int g_chdir(const char* p) { return _wchdir(W(host_path(p)).c_str()) ? fail_host() : 0; }
static GAPI char* g_getcwd(char* b, size_t n) {
    wchar_t w[1024];
    if (!_wgetcwd(w, 1024)) return nullptr;
    std::string s = U(w);
    for (auto& c : s) if (c == '\\') c = '/';
    if (!b) return g_strdup(s.c_str());
    if (s.size() + 1 > n) { t_errno = 34; return nullptr; }
    memcpy(b, s.c_str(), s.size() + 1);
    return b;
}
static GAPI char* g_realpath(const char* p, char* out) {
    wchar_t full[1024];
    if (!_wfullpath(full, W(host_path(p)).c_str(), 1024)) { t_errno = 2; return nullptr; }
    if (GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES) { t_errno = 2; return nullptr; }
    std::string s = U(full);
    for (auto& c : s) if (c == '\\') c = '/';
    if (!out) return g_strdup(s.c_str());
    strncpy(out, s.c_str(), 4096);
    return out;
}
static GAPI int64_t g_readlink(const char* p, char*, size_t) { lumen_log("readlink %s -> EINVAL", p); return fail(22); }
static GAPI int g_eperm() { return fail(1); }
static GAPI int g_renameat_log(int, const char* a, int, const char* b) { lumen_log("renameat %s -> %s: EPERM", a, b); return fail(1); }
static GAPI int64_t g_pathconf(const char*, int n) { return n == 3 /*_PC_NAME_MAX*/ ? 255 : 4096; }
static GAPI int64_t g_sendfile(int out, int in, int64_t* off, size_t n) {
    char buf[65536];
    if (off) _lseeki64(in, *off, SEEK_SET);
    int64_t done = 0;
    while ((size_t)done < n) { int r = _read(in, buf, (unsigned)std::min<size_t>(sizeof buf, n - done)); if (r <= 0) break; _write(out, buf, r); done += r; }
    if (off) *off += done;
    return done;
}
struct g_statvfs { uint64_t f_bsize, f_frsize, f_blocks, f_bfree, f_bavail, f_files, f_ffree, f_favail, f_fsid, f_flag, f_namemax; uint32_t spare[6]; };
static GAPI int g_statvfs_fn(const char* p, g_statvfs* s) {
    memset(s, 0, sizeof(*s));
    ULARGE_INTEGER avail, total, freeb;
    std::string hp = host_path(p);
    if (!GetDiskFreeSpaceExW(W(hp.size() > 2 && hp[1] == ':' ? hp.substr(0, 3) : std::string("C:/")).c_str(), &avail, &total, &freeb)) return fail(2);
    s->f_bsize = s->f_frsize = 4096; s->f_blocks = total.QuadPart / 4096; s->f_bfree = freeb.QuadPart / 4096; s->f_bavail = avail.QuadPart / 4096;
    s->f_files = 1000000; s->f_ffree = s->f_favail = 500000; s->f_namemax = 255;
    return 0;
}

// ---------------- dirent ----------------
struct g_dirent { uint64_t d_ino; int64_t d_off; uint16_t d_reclen; uint8_t d_type; char d_name[256]; };
struct GDir { HANDLE h; WIN32_FIND_DATAW fd; bool first, end; g_dirent ent; int fd_num; std::string path; };
static GDir* open_dir(const std::string& hp) {
    GDir* d = new GDir();
    d->path = hp;
    d->h = FindFirstFileW(W(hp + "/*").c_str(), &d->fd);
    if (d->h == INVALID_HANDLE_VALUE) { delete d; fail(2); return nullptr; }
    d->first = true;
    d->fd_num = -1;
    return d;
}
static GAPI void* g_opendir(const char* p) { return open_dir(host_path(p)); }
static GAPI void* g_fdopendir(int fd) { std::string p = dirfd_path(fd); if (p.empty()) { fail(20); return nullptr; } GDir* d = open_dir(p.substr(0, p.size() - 1)); if (d) d->fd_num = fd; return d; }
static GAPI g_dirent* g_readdir(GDir* d) {
    if (d->end) return nullptr;
    if (!d->first && !FindNextFileW(d->h, &d->fd)) { d->end = true; return nullptr; }
    d->first = false;
    std::string n = U(d->fd.cFileName);
    memset(&d->ent, 0, sizeof(d->ent));
    strncpy(d->ent.d_name, n.c_str(), 255);
    d->ent.d_type = (d->fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 4 : 8;
    d->ent.d_reclen = sizeof(g_dirent);
    d->ent.d_ino = 1;
    return &d->ent;
}
static GAPI int g_readdir_r(GDir* d, g_dirent* e, g_dirent** out) { g_dirent* r = g_readdir(d); if (r) *e = *r; *out = r ? e : nullptr; return 0; }
static GAPI int g_closedir(GDir* d) { if (!d) return -1; FindClose(d->h); if (d->fd_num >= 0) g_close(d->fd_num); delete d; return 0; }
static GAPI void g_rewinddir(GDir* d) { FindClose(d->h); d->h = FindFirstFileW(W(d->path + "/*").c_str(), &d->fd); d->first = true; d->end = d->h == INVALID_HANDLE_VALUE; }
static GAPI int g_dirfd(GDir* d) { return d->fd_num; }

// ---------------- locale (everything is C.UTF-8) ----------------
static GAPI char* g_setlocale(int, const char* l) { static char c[] = "C"; (void)l; return c; }
static GAPI void* g_newlocale(int, const char*, void*) { static int dummy; return &dummy; }
static GAPI void* g_uselocale(void*) { return (void*)-1; }
static GAPI void g_freelocale(void*) {}
static GAPI void* g_duplocale(void* l) { return l; }
struct g_lconv { char* s[10]; char c[8]; char c2[6]; };
static GAPI g_lconv* g_localeconv() {
    static char dot[] = ".", empty[] = "";
    static g_lconv lc = {{dot, empty, empty, empty, empty, empty, empty, empty, empty, empty}, {127, 127, 127, 127, 127, 127, 127, 127}, {127, 127, 127, 127, 127, 127}};
    return &lc;
}
static GAPI int g_strcoll_l(const char* a, const char* b, void*) { return strcmp(a, b); }
static GAPI size_t g_strxfrm_l(char* d, const char* s, size_t n, void*) { size_t l = strlen(s); if (n) strncpy(d, s, n); return l; }
static GAPI int g_toupper_l(int c, void*) { return toupper(c); }
static GAPI int g_tolower_l(int c, void*) { return tolower(c); }
static GAPI char* g_nl_langinfo(int) { static char u[] = "UTF-8"; return u; }

// ---------------- signals / jumps ----------------
static GAPI void* g_signal(int, void*) { return nullptr; }
static GAPI int g_sigset(uint64_t* s) { *s = 0; return 0; }
static GAPI int g_sigfill(uint64_t* s) { *s = ~0ULL; return 0; }
static GAPI int g_sigadd(uint64_t* s, int n) { *s |= 1ULL << (n - 1); return 0; }
static GAPI int g_sigdel(uint64_t* s, int n) { *s &= ~(1ULL << (n - 1)); return 0; }
static GAPI int g_sigismember(const uint64_t* s, int n) { return (*s >> (n - 1)) & 1; }
static GAPI int g_raise(int sig) { lumen_log("guest raise(%d)", sig); if (sig == 6) g_abort(); return 0; }
static GAPI int g_kill(int pid, int sig) { lumen_log("guest kill(%d, %d) ignored", pid, sig); return 0; }

// setjmp/longjmp with SysV callee-saved registers (bionic jmp_buf is 11 longs, we use 8)
extern "C" GAPI int lumen_setjmp(void*);
extern "C" GAPI void lumen_longjmp(void*, int);
asm(R"(
.text
.globl lumen_setjmp
lumen_setjmp:
  mov %rbx, 0(%rdi)
  mov %rbp, 8(%rdi)
  mov %r12, 16(%rdi)
  mov %r13, 24(%rdi)
  mov %r14, 32(%rdi)
  mov %r15, 40(%rdi)
  lea 8(%rsp), %rdx
  mov %rdx, 48(%rdi)
  mov (%rsp), %rdx
  mov %rdx, 56(%rdi)
  xor %eax, %eax
  ret
.globl lumen_longjmp
lumen_longjmp:
  mov %esi, %eax
  test %eax, %eax
  jnz 1f
  inc %eax
1:
  mov 0(%rdi), %rbx
  mov 8(%rdi), %rbp
  mov 16(%rdi), %r12
  mov 24(%rdi), %r13
  mov 32(%rdi), %r14
  mov 40(%rdi), %r15
  mov 48(%rdi), %rsp
  jmp *56(%rdi)
)");

// ---------------- system properties (none: log what is asked) ----------------
// the few properties the game/GameActivity read; everything else is empty like on the Linux engine
static const char* prop_value(const char* name) {
    static const std::map<std::string, std::string> props = {
        {"ro.build.version.sdk", "30"}, {"ro.build.version.release", "11"}, {"ro.product.cpu.abi", "x86_64"},
        {"ro.product.cpu.abilist", "x86_64"}, {"ro.build.version.codename", "REL"}};
    auto it = props.find(name);
    return it == props.end() ? "" : it->second.c_str();
}
static GAPI int g_prop_get(const char* name, char* value) {
    const char* v = prop_value(name);
    static int logged;
    if (!*v && logged++ < 30) lumen_log("__system_property_get(%s) -> empty", name);
    strncpy(value, v, 91); value[91] = 0; // PROP_VALUE_MAX 92
    return (int)strlen(value);
}
static GAPI void* g_prop_find(const char* name) { lumen_log("__system_property_find(%s) -> none", name); return nullptr; }
static GAPI int g_prop_read(const void*, char* n, char* v) { if (n) n[0] = 0; if (v) v[0] = 0; return 0; }
static GAPI int g_prop_foreach(void*, void*) { return 0; }

// ---------------- syslog / misc ----------------
static GAPI void g_syslog(int prio, const char* fmt, ...) { lumen_log("guest syslog(%d): %s", prio, fmt); }
static GAPI void g_void() {}
static GAPI int g_register_atfork(void*, void*, void*, void*) { return 0; }

// math functions whose host signature differs (long is 32-bit on Windows)
static GAPI long long g_lround(double v) { return llround(v); }
static GAPI long long g_lroundf(float v) { return llroundf(v); }
static GAPI long long g_lrint(double v) { return llrint(v); }
static GAPI long long g_lrintf(float v) { return llrintf(v); }
static GAPI void g_sincos(double x, double* s, double* c) { *s = sin(x); *c = cos(x); }
static GAPI void g_sincosf(float x, float* s, float* c) { *s = sinf(x); *c = cosf(x); }

static GAPI int g_getsid() { return 1; }
static GAPI int g_enosys() { return fail(38); }
// bionic x86_64 struct sysinfo: totalram @32, freeram @40, procs @80, mem_unit @104, size 112
static GAPI int g_sysinfo(uint8_t* si) {
    memset(si, 0, 112);
    MEMORYSTATUSEX ms{sizeof(ms)};
    GlobalMemoryStatusEx(&ms);
    *(int64_t*)si = (int64_t)(GetTickCount64() / 1000);
    *(uint64_t*)(si + 32) = ms.ullTotalPhys; *(uint64_t*)(si + 40) = ms.ullAvailPhys;
    *(uint64_t*)(si + 64) = ms.ullTotalPageFile; *(uint64_t*)(si + 72) = ms.ullAvailPageFile;
    *(uint16_t*)(si + 80) = 1; *(uint32_t*)(si + 104) = 1;
    return 0;
}
// Itanium C++ ABI guards (first byte = initialized); one recursive lock is enough for static-init guards
static CRITICAL_SECTION g_guard_cs = [] { CRITICAL_SECTION c; InitializeCriticalSection(&c); return c; }();
static GAPI int g_guard_acquire(uint8_t* g) { if (__atomic_load_n(g, __ATOMIC_ACQUIRE)) return 0; EnterCriticalSection(&g_guard_cs); if (*g) { LeaveCriticalSection(&g_guard_cs); return 0; } return 1; }
static GAPI void g_guard_release(uint8_t* g) { __atomic_store_n(g, 1, __ATOMIC_RELEASE); LeaveCriticalSection(&g_guard_cs); }
static GAPI void g_guard_abort(uint8_t*) { LeaveCriticalSection(&g_guard_cs); }
[[noreturn]] static GAPI void g_pure_virtual() { lumen_log("LAST: pure virtual function called from %p", __builtin_return_address(0)); ExitProcess(134); }
static GAPI void* g_aligned_alloc(size_t a, size_t n) { return mem_alloc(n, a); }
static GAPI char* g_gnu_strerror_r(int e, char* b, size_t n) { snprintf(b, n, "%s", strerror(e)); return b; }
static GAPI int g_isascii(int c) { return (unsigned)c < 128; }
static SymbolMap* g_fmt_target;

void shim_libc_symbols(SymbolMap& m) {
    BCryptGenRandom(nullptr, g_at_random, sizeof g_at_random, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
#define R(n, f) m[#n] = (void*)(f)
    R(__errno, g___errno);
    // memory
    R(malloc, g_malloc); R(free, g_free);
    R(__cxa_guard_acquire, g_guard_acquire); R(__cxa_guard_release, g_guard_release); R(__cxa_guard_abort, g_guard_abort); R(__cxa_pure_virtual, g_pure_virtual);
    R(_Znwm, g_malloc); R(_Znam, g_malloc); R(_ZdlPv, g_free); R(_ZdaPv, g_free); R(_ZdlPvm, g_free); R(_ZdaPvm, g_free); R(calloc, g_calloc); R(realloc, g_realloc); R(posix_memalign, g_posix_memalign);
    R(memalign, g_memalign); R(aligned_alloc, g_aligned_alloc); R(valloc, g_valloc);
    R(malloc_usable_size, g_malloc_usable_size); R(mallinfo, g_mallinfo); R(strdup, g_strdup); R(strndup, g_strndup);
    R(mmap, g_mmap); R(mmap64, g_mmap); R(munmap, g_munmap); R(mprotect, g_mprotect); R(madvise, g_madvise); R(mremap, g_mremap);
    R(mlock, g_zero_ret); R(munlock, g_zero_ret); R(msync, g_zero_ret);
    // string
    R(memchr, SYSV(::memchr)); R(memcmp, SYSV(::memcmp)); R(memcpy, SYSV(::memcpy));
    R(memmove, SYSV(::memmove)); R(memset, SYSV(::memset)); R(strlen, SYSV(::strlen)); R(strnlen, SYSV(::strnlen));
    R(strcmp, SYSV(::strcmp)); R(strncmp, SYSV(::strncmp)); R(strcpy, SYSV(::strcpy)); R(strncpy, SYSV(::strncpy));
    R(strcat, SYSV(::strcat)); R(strncat, SYSV(::strncat)); R(strchr, SYSV(::strchr));
    R(strrchr, SYSV(::strrchr)); R(strstr, SYSV(::strstr));
    R(strspn, SYSV(::strspn)); R(strcspn, SYSV(::strcspn)); R(strpbrk, SYSV(::strpbrk));
    R(strcoll, SYSV(::strcoll)); R(strxfrm, SYSV(::strxfrm)); R(strerror, g_strerror); R(strerror_r, g_strerror_r);
    R(__gnu_strerror_r, g_gnu_strerror_r);
    R(strcasecmp, g_strcasecmp); R(strncasecmp, g_strncasecmp); R(strtok, SYSV(::strtok)); R(strtok_r, g_strtok_r);
    R(memmem, g_memmem); R(memrchr, g_memrchr); R(strsep, g_strsep); R(stpcpy, g_stpcpy);
    R(strlcpy, SYSV(::strlcpy)); R(strlcat, SYSV(::strlcat));
    R(__memcpy_chk, g_memcpy_chk); R(__memmove_chk, g_memmove_chk); R(__memset_chk, g_memset_chk); R(__strlen_chk, g_strlen_chk);
    R(__strcpy_chk, g_strcpy_chk); R(__strcat_chk, g_strcat_chk); R(__strncpy_chk, g_strncpy_chk); R(__strncpy_chk2, g_strncpy_chk2);
    R(__strncat_chk, g_strncat_chk); R(__strchr_chk, g_strchr_chk); R(__strrchr_chk, g_strrchr_chk); R(__strlcpy_chk, g_strlcpy_chk);
    R(__strlcat_chk, g_strlcat_chk);
    // stdlib
    R(atoi, SYSV(::atoi)); R(atol, g_atol); R(atoll, SYSV(::atoll)); R(atof, SYSV(::atof));
    R(strtol, g_strtol); R(strtoll, g_strtol); R(strtoul, g_strtoul); R(strtoull, g_strtoul); R(strtoimax, g_strtol); R(strtoumax, g_strtoul);
    R(strtod, g_strtod); R(strtof, g_strtof); R(strtold, g_strtold); R(strtoll_l, g_strtoll_l); R(strtoull_l, g_strtoull_l);
    R(strtold_l, g_strtold_l); R(strtod_l, g_strtod_l); R(strtof_l, g_strtof_l);
    R(abs, SYSVT(::abs, int (*)(int))); R(labs, g_labs); R(llabs, g_labs); R(ldiv, g_ldiv); R(lldiv, g_ldiv);
    R(rand, g_rand); R(srand, g_srand); R(random, g_random); R(srandom, g_srandom); R(rand_r, g_rand_r);
    R(arc4random, g_arc4random); R(arc4random_buf, g_arc4random_buf); R(arc4random_uniform, g_arc4random_uniform);
    R(getentropy, g_getentropy); R(getrandom, g_getrandom);
    R(qsort, g_qsort); R(bsearch, g_bsearch); R(getenv, g_getenv); R(setenv, g_setenv); R(unsetenv, g_unsetenv);
    R(__cxa_atexit, g_cxa_atexit); R(__cxa_finalize, g_cxa_finalize); R(__cxa_thread_atexit_impl, g_cxa_thread_atexit_impl);
    R(atexit, g_atexit_fn); R(exit, g_exit); R(_exit, g__exit); R(_Exit, g__exit); R(abort, g_abort);
    R(android_set_abort_message, g_android_set_abort_message); R(__assert2, g_assert2); R(__stack_chk_fail, g_stack_chk_fail);
    R(getauxval, g_getauxval); R(sysconf, g_sysconf); R(getpagesize, g_getpagesize); R(getpid, g_getpid); R(getppid, g_getppid);
    R(gettid, g_gettid); R(getuid, g_getuid); R(geteuid, g_getuid); R(getgid, g_getuid); R(getegid, g_getuid); R(getsid, g_getsid);
    R(syscall, g_syscall); R(sysinfo, g_sysinfo);
    R(fork, g_enosys); R(vfork, g_enosys); R(execl, g_enosys); R(execlp, g_enosys); R(execv, g_enosys); R(execvp, g_enosys); R(execve, g_enosys); R(uname, g_uname); R(gethostname, g_gethostname); R(getrlimit, g_getrlimit); R(setrlimit, g_zero_ret);
    R(getrusage, g_getrusage); R(getpriority, g_zero_ret); R(setpriority, g_zero_ret); R(prctl, g_zero_ret);
    R(sched_yield, g_sched_yield); R(sched_getaffinity, g_sched_getaffinity); R(sched_setaffinity, g_zero_ret);
    R(sched_get_priority_max, g_sched_prio_max); R(sched_get_priority_min, g_zero_ret); R(sched_getcpu, g_zero_ret);
    // time
    R(clock_gettime, g_clock_gettime); R(clock_getres, g_clock_getres); R(gettimeofday, g_gettimeofday); R(time, g_time);
    R(clock, g_clock); R(nanosleep, g_nanosleep); R(usleep, g_usleep); R(sleep, g_sleep);
    R(localtime_r, g_localtime_r); R(gmtime_r, g_gmtime_r); R(localtime, g_localtime); R(gmtime, g_gmtime); R(mktime, g_mktime);
    R(timegm, g_timegm); R(strftime, g_strftime); R(strftime_l, g_strftime_l); R(difftime, g_difftime); R(tzset, g_tzset); R(strptime, g_strptime);
    // stdio
    R(__sF, g_sF); R(stdin, &g_stdin_p); R(stdout, &g_stdout_p); R(stderr, &g_stderr_p);
    R(fopen, g_fopen); R(fopen64, g_fopen); R(fdopen, g_fdopen); R(freopen, g_freopen); R(fclose, g_fclose); R(fread, g_fread); R(fwrite, g_fwrite);
    R(fgets, g_fgets); R(__fgets_chk, g_fgets_chk); R(fputs, g_fputs); R(puts, g_puts); R(fputc, g_fputc); R(putc, g_fputc); R(putchar, g_putchar);
    R(fgetc, g_fgetc); R(getc, g_fgetc); R(getc_unlocked, g_fgetc); R(putc_unlocked, g_fputc); R(ungetc, g_ungetc); R(fflush, g_fflush);
    R(fseek, g_fseeko); R(fseeko, g_fseeko); R(fseeko64, g_fseeko); R(ftell, g_ftello); R(ftello, g_ftello); R(ftello64, g_ftello);
    R(rewind, g_rewind); R(feof, g_feof); R(ferror, g_ferror); R(clearerr, g_clearerr); R(fileno, g_fileno); R(setvbuf, g_setvbuf);
    R(setbuf, g_setbuf); R(perror, g_perror); R(tmpfile, g_tmpfile); R(flockfile, g_flockfile); R(funlockfile, g_funlockfile);
    R(getline, g_getline); R(getdelim, g_getdelim); R(popen, g_popen); R(pclose, g_eperm);
    // fds and files
    R(open, g_open); R(open64, g_open); R(__open_2, g_open_2); R(openat, g_openat); R(__openat_2, g_openat); R(close, g_close);
    R(read, g_read); R(__read_chk, g_read_chk); R(write, g_write); R(lseek, g_lseek); R(lseek64, g_lseek); R(pread, g_pread);
    R(pread64, g_pread); R(__pread_chk, g_pread_chk); R(__pread64_chk, g_pread_chk); R(environ, __p__environ()); R(pwrite, g_pwrite); R(pwrite64, g_pwrite); R(dup, g_dup); R(dup2, g_dup2); R(pipe, g_pipe); R(isatty, g_isatty);
    R(fsync, g_fsync); R(fdatasync, g_fsync); R(ftruncate, g_ftruncate); R(ftruncate64, g_ftruncate); R(fcntl, g_fcntl);
    R(flock, g_zero_ret);
    R(stat, g_stat_fn); R(stat64, g_stat_fn); R(lstat, g_stat_fn); R(lstat64, g_stat_fn); R(fstat, g_fstat); R(fstat64, g_fstat);
    R(fstatat, g_fstatat); R(fstatat64, g_fstatat); R(access, g_access); R(faccessat, g_faccessat); R(mkdir, g_mkdir); R(mkdirat, g_mkdirat);
    R(rmdir, g_rmdir); R(unlink, g_unlink); R(unlinkat, g_unlinkat); R(remove, g_remove); R(rename, g_rename); R(renameat, g_renameat_log);
    R(chdir, g_chdir); R(getcwd, g_getcwd); R(realpath, g_realpath); R(readlink, g_readlink); R(symlink, g_link_eperm); R(link, g_link_eperm);
    R(chmod, g_zero_ret); R(fchmod, g_zero_ret); R(fchmodat, g_zero_ret); R(chown, g_zero_ret); R(fchown, g_zero_ret); R(lchown, g_zero_ret);
    R(utime, g_zero_ret); R(utimes, g_zero_ret); R(utimensat, g_zero_ret); R(futimens, g_zero_ret); R(truncate, g_eperm);
    R(pathconf, g_pathconf); R(fpathconf, g_pathconf); R(sendfile, g_sendfile); R(statvfs, g_statvfs_fn); R(statvfs64, g_statvfs_fn);
    R(umask, g_zero_ret);
    R(opendir, g_opendir); R(fdopendir, g_fdopendir); R(readdir, g_readdir); R(readdir64, g_readdir); R(readdir_r, g_readdir_r);
    R(closedir, g_closedir); R(rewinddir, g_rewinddir); R(dirfd, g_dirfd);
    // locale / ctype
    R(setlocale, g_setlocale); R(newlocale, g_newlocale); R(uselocale, g_uselocale); R(freelocale, g_freelocale); R(duplocale, g_duplocale);
    R(localeconv, g_localeconv); R(strcoll_l, g_strcoll_l); R(strxfrm_l, g_strxfrm_l); R(toupper_l, g_toupper_l); R(tolower_l, g_tolower_l);
    R(nl_langinfo, g_nl_langinfo);
    R(_ctype_, &shim::_ctype_); R(_tolower_tab_, &shim::_tolower_tab_); R(_toupper_tab_, &shim::_toupper_tab_);
    R(isalnum, SYSV(shim::isalnum)); R(isalpha, SYSV(shim::isalpha)); R(isblank, SYSV(shim::isblank)); R(iscntrl, SYSV(shim::iscntrl));
    R(isdigit, SYSV(shim::isdigit)); R(isgraph, SYSV(shim::isgraph)); R(islower, SYSV(shim::islower)); R(isprint, SYSV(shim::isprint));
    R(ispunct, SYSV(shim::ispunct)); R(isspace, SYSV(shim::isspace)); R(isupper, SYSV(shim::isupper)); R(isxdigit, SYSV(shim::isxdigit));
    R(isascii, g_isascii);
    R(toupper, SYSVT(::toupper, int (*)(int))); R(tolower, SYSVT(::tolower, int (*)(int)));
    // signals / jumps
    R(signal, g_signal); R(bsd_signal, g_signal); R(sigaction, g_zero_ret); R(sigemptyset, g_sigset); R(sigfillset, g_sigfill);
    R(sigaddset, g_sigadd); R(sigdelset, g_sigdel); R(sigismember, g_sigismember); R(sigprocmask, g_zero_ret);
    R(pthread_sigmask, g_zero_ret); R(sigaltstack, g_zero_ret); R(raise, g_raise); R(kill, g_kill); R(alarm, g_zero_ret);
    R(setjmp, lumen_setjmp); R(_setjmp, lumen_setjmp); R(sigsetjmp, lumen_setjmp); R(longjmp, lumen_longjmp); R(_longjmp, lumen_longjmp);
    R(siglongjmp, lumen_longjmp);
    // properties, logs, misc
    R(__system_property_get, g_prop_get); R(__system_property_find, g_prop_find); R(__system_property_read, g_prop_read);
    R(__system_property_foreach, g_prop_foreach);
    R(openlog, g_void); R(closelog, g_void); R(syslog, g_syslog); R(__register_atfork, g_register_atfork);
    // libm (bionic has them in libm.so, the guest finds them in libc.so too through the global group)
#define M1(n) R(n, SYSVT(::n, double (*)(double)))
#define M1F(n) R(n, SYSVT(::n, float (*)(float)))
#define M2(n) R(n, SYSVT(::n, double (*)(double, double)))
#define M2F(n) R(n, SYSVT(::n, float (*)(float, float)))
    M1(acos); M1(asin); M1(atan); M1(cos); M1(sin); M1(tan); M1(cosh); M1(sinh); M1(tanh); M1(acosh); M1(asinh); M1(atanh);
    M1(exp); M1(exp2); M1(expm1); M1(log); M1(log10); M1(log1p); M1(log2); M1(sqrt); M1(cbrt); M1(ceil); M1(floor); M1(round);
    M1(trunc); M1(fabs); M1(rint); M1(nearbyint); M1(erf); M1(erfc); M1(tgamma); M1(lgamma); M1(logb);
    M1F(acosf); M1F(asinf); M1F(atanf); M1F(cosf); M1F(sinf); M1F(tanf); M1F(coshf); M1F(sinhf); M1F(tanhf); M1F(acoshf); M1F(asinhf); M1F(atanhf);
    M1F(expf); M1F(exp2f); M1F(expm1f); M1F(logf); M1F(log10f); M1F(log1pf); M1F(log2f); M1F(sqrtf); M1F(cbrtf); M1F(ceilf); M1F(floorf);
    M1F(roundf); M1F(truncf); M1F(fabsf); M1F(rintf); M1F(nearbyintf); M1F(erff); M1F(logbf);
    M2(atan2); M2(pow); M2(fmod); M2(hypot); M2(fmax); M2(fmin); M2(nextafter); M2(remainder); M2(copysign); M2(fdim);
    M2F(atan2f); M2F(powf); M2F(fmodf); M2F(hypotf); M2F(fmaxf); M2F(fminf); M2F(nextafterf); M2F(remainderf); M2F(copysignf); M2F(fdimf);
    R(fma, SYSVT(::fma, double (*)(double, double, double))); R(fmaf, SYSVT(::fmaf, float (*)(float, float, float)));
    R(modf, SYSVT(::modf, double (*)(double, double*))); R(modff, SYSVT(::modff, float (*)(float, float*)));
    R(frexp, SYSVT(::frexp, double (*)(double, int*))); R(frexpf, SYSVT(::frexpf, float (*)(float, int*)));
    R(frexpl, g_frexpl); R(ldexp, SYSVT(::ldexp, double (*)(double, int)));
    R(ldexpf, SYSVT(::ldexpf, float (*)(float, int))); R(ldexpl, g_ldexpl);
    R(scalbn, SYSVT(::scalbn, double (*)(double, int))); R(scalbnf, SYSVT(::scalbnf, float (*)(float, int)));
    R(ilogb, SYSVT(::ilogb, int (*)(double))); R(ilogbf, SYSVT(::ilogbf, int (*)(float)));
    R(llround, SYSVT(::llround, long long (*)(double))); R(llroundf, SYSVT(::llroundf, long long (*)(float)));
    R(lround, g_lround); R(lroundf, g_lroundf); R(lrint, g_lrint); R(lrintf, g_lrintf); R(llrint, g_lrint); R(llrintf, g_lrintf);
    R(nan, SYSVT(::nan, double (*)(const char*))); R(nanf, SYSVT(::nanf, float (*)(const char*)));
    R(sincos, g_sincos); R(sincosf, g_sincosf);
#undef R
    g_fmt_target = &m;
    lumen_fmt_add_symbols([](const char* n, void* f) { (*g_fmt_target)[n] = f; });
}
