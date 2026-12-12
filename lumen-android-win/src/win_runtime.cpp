// Windows runtime for guest code: stage log, canary (fs:0x28) rewrite, raw-syscall traps,
// missing-symbol stubs, crash line. Linker events arrive via lumen_win_linker_event().
#include <atomic>
#include <thread>
#include "common.h"
#include <windows.h>
#include <tlhelp32.h>
#include <cstdarg>
#include <cstring>
#include <mutex>
#include <vector>
#include <map>
#include <algorithm>
#include <functional>
#include <string_view>
#include <mcpelauncher/linker.h>

static FILE* g_log;
static std::mutex g_log_mx;

void lumen_log_open(const std::string& path) { g_log = fopen(path.c_str(), "w"); }

void lumen_log(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::lock_guard<std::mutex> lk(g_log_mx);
    // A line the game repeats hundreds of times a second (1.26.62.1: "Image failed to load from memory", ~1,100/s) cost
    // a flushed file write each and showed up as short stutters: after 5 copies, one line per 10 s with the count.
    struct Seen { size_t hash; unsigned count; DWORD lastTick; unsigned skipped; };
    static Seen seen[16];
    static unsigned next;
    size_t h = std::hash<std::string_view>{}(std::string_view(buf));
    Seen* e = nullptr;
    for (Seen& x : seen) if (x.count && x.hash == h) e = &x;
    if (!e) { e = &seen[next++ % 16]; *e = Seen{h, 0, 0, 0}; }
    const DWORD now = GetTickCount();
    if (++e->count > 5) {
        if (now - e->lastTick < 10000) { e->skipped++; return; }
        snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), " [repeated %u more times in the last 10 s]", e->skipped);
        e->skipped = 0;
    }
    e->lastTick = now;
    for (FILE* f : {g_log, stderr}) {
        if (!f) continue;
        fprintf(f, "%02d:%02d:%02d.%03d [%5lu] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentThreadId(), buf);
        fflush(f);
    }
}

// ---- where is an address: guest lib (via linker) or host module ----
static std::string describe(const void* addr) {
    char out[512];
    Dl_info info{};
    if (linker::dladdr(addr, &info) && info.dli_fname) {
        const char* base = strrchr(info.dli_fname, '/');
        snprintf(out, sizeof(out), "guest %s+0x%llx%s%s", base ? base + 1 : info.dli_fname,
                 (unsigned long long)((uintptr_t)addr - (uintptr_t)info.dli_fbase), info.dli_sname ? " " : "", info.dli_sname ? info.dli_sname : "");
        return out;
    }
    HMODULE mod;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &mod)) {
        char name[MAX_PATH];
        GetModuleFileNameA(mod, name, sizeof(name));
        const char* base = strrchr(name, '\\');
        snprintf(out, sizeof(out), "host %s+0x%llx", base ? base + 1 : name, (unsigned long long)((uintptr_t)addr - (uintptr_t)mod));
        return out;
    }
    snprintf(out, sizeof(out), "unknown %p", addr);
    return out;
}

// ---- stack canary: `mov %fs:0x28,%reg` -> `mov %gs:<TEB.TlsSlots[i]>,%reg` ----
unsigned g_canary_tls_index;
static uint32_t g_canary_disp;

static bool is_canary_site(const uint8_t* p) {
    // 64 4x 8B /r(mod=00,rm=100) 25 28 00 00 00
    return p[0] == 0x64 && (p[1] & 0xF0) == 0x40 && p[2] == 0x8B && (p[3] & 0xC7) == 0x04 && p[4] == 0x25 &&
           p[5] == 0x28 && p[6] == 0 && p[7] == 0 && p[8] == 0;
}
static void rewrite_canary_site(uint8_t* p) {
    p[0] = 0x65;
    memcpy(p + 5, &g_canary_disp, 4);
}

size_t patch_code_range(uint8_t* start, size_t len) {
    if (len < 9) return 0;
    size_t n = 0;
    for (uint8_t *p = start, *end = start + len - 9; p <= end; p++) {
        if (*p == 0x64 && is_canary_site(p)) {
            rewrite_canary_site(p);
            n++;
            p += 8;
        }
    }
    return n;
}

// ---- raw `syscall` (0f 05) sites from per-version offset tables -> ud2, trapped in the VEH ----
// Breakpad in libminecraftpe.so (file offset == vaddr in its text segment) + pairip stub, one table per game version.
// Made with: objdump -d --no-show-raw-insn libminecraftpe.so | grep -E '^\s*[0-9a-f]+:\s+syscall\s*$'
static const uint32_t kMcpeSyscalls_1_26_62_1[] = {
#include "syscall_sites_mcpe_1_26_62_1.inc"
};
static const uint32_t kMcpeSyscalls_1_26_70_3[] = {
#include "syscall_sites_mcpe_1_26_70_3.inc"
};
static const uint32_t kPairipSyscalls_1_26_62_1[] = {0x17182};
static const uint32_t kPairipSyscalls_1_26_70_3[] = {0x176a2};
struct SyscallTable { const char* lib; const char* version; const uint32_t* offs; size_t count; };
#define TABLE(lib, v, t) {lib, v, t, sizeof(t) / 4}
static const SyscallTable kSyscallTables[] = {
    TABLE("libminecraftpe.so", "1.26.62.1", kMcpeSyscalls_1_26_62_1), TABLE("libminecraftpe.so", "1.26.70.3", kMcpeSyscalls_1_26_70_3),
    TABLE("libpairipcore.so", "1.26.62.1", kPairipSyscalls_1_26_62_1), TABLE("libpairipcore.so", "1.26.70.3", kPairipSyscalls_1_26_70_3)};
#undef TABLE

struct SyscallSite { uintptr_t addr; bool patched; };
static std::vector<SyscallSite> g_sys_sites;
static std::mutex g_sys_mx;

// a site is 0f 05, or 0f 0b once patched (the rescan after DT_INIT)
static bool table_matches(uintptr_t load_bias, const SyscallTable& t) {
    for (size_t i = 0; i < t.count; i++) {
        const uint8_t* p = (const uint8_t*)(load_bias + t.offs[i]);
        if (!(p[0] == 0x0f && (p[1] == 0x05 || p[1] == 0x0b))) return false;
    }
    return true;
}

static size_t patch_syscall_table(uintptr_t load_bias, const SyscallTable& t) {
    size_t n = 0;
    std::lock_guard<std::mutex> lk(g_sys_mx);
    for (size_t i = 0; i < t.count; i++) {
        uint8_t* p = (uint8_t*)(load_bias + t.offs[i]);
        if (p[0] == 0x0f && p[1] == 0x05) {
            p[1] = 0x0b;
            g_sys_sites.push_back({(uintptr_t)p, true});
            n++;
        }
    }
    return n;
}

static bool is_syscall_site(uintptr_t a) {
    std::lock_guard<std::mutex> lk(g_sys_mx);
    for (auto& s : g_sys_sites)
        if (s.addr == a) return true;
    return false;
}

static void patch_syscalls_for(const char* name, uintptr_t load_bias, bool after_init) {
    const char* base = strrchr(name, '/');
    base = base ? base + 1 : name;
    const char* b2 = strrchr(base, '\\');
    base = b2 ? b2 + 1 : base;
    bool known = false;
    for (auto& t : kSyscallTables) {
        if (strcmp(base, t.lib)) continue;
        known = true;
        // only a table whose every site is a syscall: a wrong version's offsets would hit random code
        if (!table_matches(load_bias, t)) continue;
        size_t n = patch_syscall_table(load_bias, t);
        lumen_log("%s: syscall sites (%s table) patched %zu of %zu%s", base, t.version, n, t.count, after_init ? " [after DT_INIT]" : "");
        return;
    }
    if (known) lumen_log("%s: no syscall site table matches this build, raw syscalls not trapped", base);
}

static void flush_missing(const char* lib);

// ---- linker events (bionic linker, _WIN32 hooks) ----
struct Phdr64 { uint32_t p_type, p_flags; uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align; };
#define ElfW(t) t##64
typedef uint64_t Addr64;
enum { PT_LOAD = 1, PF_X = 1 };
static size_t patch_exec_segments(const ElfW(Phdr)* phdr, size_t phnum, ElfW(Addr) load_bias) {
    size_t n = 0;
    for (size_t i = 0; i < phnum; i++)
        if (phdr[i].p_type == PT_LOAD && (phdr[i].p_flags & PF_X))
            n += patch_code_range((uint8_t*)(load_bias + phdr[i].p_vaddr), phdr[i].p_memsz);
    return n;
}

extern "C" void lumen_win_linker_event(int ev, const char* name, const ElfW(Phdr)* phdr, size_t phnum, ElfW(Addr) load_bias) {
    switch (ev) {
    case 0: {
        size_t n = patch_exec_segments(phdr, phnum, load_bias);
        lumen_log("loaded lib %s at 0x%llx, canary sites patched %zu", name, (unsigned long long)load_bias, n);
        patch_syscalls_for(name, load_bias, false);
        break;
    }
    case 1:
        flush_missing(name);
        lumen_log("constructors begin %s", name);
        break;
    case 2: {
        size_t n = patch_exec_segments(phdr, phnum, load_bias);
        patch_syscalls_for(name, load_bias, true);
        lumen_log("DT_INIT done %s, rescan canary sites patched %zu", name, n);
        break;
    }
    case 3:
        lumen_log("INIT_ARRAY done %s", name);
        break;
    }
}

// ---- missing symbols: a tiny stub per name that logs and returns 0 ----
static std::map<std::string, std::string> g_missing_by_lib;
static std::mutex g_missing_mx;
void note_missing_stub(const char* lib, const char* name, bool data) {
    std::lock_guard<std::mutex> lk(g_missing_mx);
    g_missing_by_lib[lib] += std::string(data ? "[data]" : "") + name + " ";
}
static void flush_missing(const char* lib) {
    std::lock_guard<std::mutex> lk(g_missing_mx);
    auto it = g_missing_by_lib.find(lib);
    if (it == g_missing_by_lib.end()) return;
    size_t n = std::count(it->second.begin(), it->second.end(), ' ');
    lumen_log("%s: %zu imports stubbed (nobody provides them): %s", lib, n, it->second.c_str());
    g_missing_by_lib.erase(it);
}
static bool g_missing_abort;
static GAPI long missing_called(const char* name) {
    void* ret = __builtin_return_address(0);
    static std::map<std::string, int> calls;
    static std::mutex mx;
    int n;
    { std::lock_guard<std::mutex> lk(mx); n = ++calls[name]; }
    if (n <= 3 || g_missing_abort) lumen_log("MISSING symbol called: %s from %s%s%s", name, describe(ret).c_str(), g_missing_abort ? " -> abort" : " -> returns 0", n == 3 ? " (further calls not logged)" : "");
    if (g_missing_abort) {
        lumen_log("LAST: missing symbol %s", name);
        ExitProcess(3);
    }
    return 0;
}

void* make_missing_stub(const char* name) {
    static uint8_t* arena;
    static size_t used, cap;
    static std::mutex mx;
    std::lock_guard<std::mutex> lk(mx);
    if (!arena || used + 32 > cap) {
        cap = 1 << 20;
        arena = (uint8_t*)VirtualAlloc(nullptr, cap, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        used = 0;
    }
    uint8_t* p = arena + used;
    used += 32;
    const char* keep = strdup(name);
    void* h = (void*)&missing_called;
    p[0] = 0x48; p[1] = 0xBF; memcpy(p + 2, &keep, 8);   // movabs rdi, name
    p[10] = 0x48; p[11] = 0xB8; memcpy(p + 12, &h, 8);   // movabs rax, handler
    p[20] = 0xFF; p[21] = 0xE0;                         // jmp rax
    return p;
}

// ---- vectored exception handler ----
static LONG CALLBACK veh(EXCEPTION_POINTERS* ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    CONTEXT* c = ep->ContextRecord;
    uint8_t* ip = (uint8_t*)c->Rip;
    MEMORY_BASIC_INFORMATION mbi;
    bool ip_ok = VirtualQuery(ip, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
                 (uint8_t*)mbi.BaseAddress + mbi.RegionSize - ip >= 16;
    if (!ip_ok) ip = (uint8_t*)"\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"; // a jump to garbage: nothing to decode
    if (code == EXCEPTION_ILLEGAL_INSTRUCTION && ip[0] == 0x0f && ip[1] == 0x0b && is_syscall_site(c->Rip)) {
        long long nr = (long long)c->Rax, ret = -38; // -ENOSYS
        if (nr == 39) ret = GetCurrentProcessId();
        else if (nr == 186) ret = GetCurrentThreadId();
        lumen_log("trapped syscall nr=%lld rdi=0x%llx rsi=0x%llx rdx=0x%llx at %s -> %lld", nr, (unsigned long long)c->Rdi,
                  (unsigned long long)c->Rsi, (unsigned long long)c->Rdx, describe(ip).c_str(), ret);
        c->Rax = (DWORD64)ret;
        c->Rip += 2;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    // real Windows: an unpatched fs:0x28 read faults; patch the site and retry (Wine never gets here, its fs is glibc's TCB)
    if (code == EXCEPTION_ACCESS_VIOLATION && is_canary_site(ip)) {
        rewrite_canary_site(ip);
        static volatile long lazy;
        if (InterlockedIncrement(&lazy) <= 20) lumen_log("lazy canary patch at %s", describe(ip).c_str());
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_ILLEGAL_INSTRUCTION: case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO: case EXCEPTION_STACK_OVERFLOW: case EXCEPTION_DATATYPE_MISALIGNMENT:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: case EXCEPTION_INT_OVERFLOW: break;
    default: return EXCEPTION_CONTINUE_SEARCH;
    }
    static volatile long once;
    if (InterlockedIncrement(&once) > 3) return EXCEPTION_CONTINUE_SEARCH;
    const char* what = code == EXCEPTION_ACCESS_VIOLATION ? (ep->ExceptionRecord->ExceptionInformation[0] == 8 ? "execute" : ep->ExceptionRecord->ExceptionInformation[0] ? "write" : "read") : "";
    lumen_log("CRASH (first chance) code=0x%08lx %s addr=0x%llx at %s", code, what,
              (unsigned long long)(code == EXCEPTION_ACCESS_VIOLATION ? ep->ExceptionRecord->ExceptionInformation[1] : 0), describe((void*)c->Rip).c_str());
    lumen_log("  rax=%llx rbx=%llx rcx=%llx rdx=%llx rsi=%llx rdi=%llx rbp=%llx rsp=%llx", c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->Rbp, c->Rsp);
    // poor man's backtrace: code addresses on the stack that belong to guest libs
    uint64_t* sp = (uint64_t*)c->Rsp;
    int shown = 0;
    for (int i = 0; i < 512 && shown < 12; i++) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(sp + i, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) break;
        Dl_info info{};
        HMODULE hm = nullptr;
        MEMORY_BASIC_INFORMATION cm;
        bool host_code = sp[i] > 0x10000 && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)sp[i], &hm) &&
                         hm == GetModuleHandleA(nullptr) && VirtualQuery((void*)sp[i], &cm, sizeof cm) && (cm.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE));
        if (host_code || (sp[i] > 0x10000 && linker::dladdr((void*)sp[i], &info) && info.dli_fname)) {
            lumen_log("  stack[%d] %s", i, describe((void*)sp[i]).c_str());
            shown++;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// ---- LUMEN_STACK_DUMP=1 (test only): when a file "lumen-dump-stacks" appears in the working directory,
// log where every thread is (RIP plus the return addresses found on its stack), then delete the file ----
static bool after_call(uint64_t v) {
    MEMORY_BASIC_INFORMATION m;
    if (v < 0x10000 || !VirtualQuery((void*)(v - 7), &m, sizeof m) || m.State != MEM_COMMIT ||
        !(m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) ||
        (uintptr_t)m.BaseAddress + m.RegionSize < v)
        return false;
    const uint8_t* p = (const uint8_t*)v;
    return p[-5] == 0xE8 || (p[-2] == 0xFF && (p[-1] & 0xF8) == 0xD0) || (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10) ||
           (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10) || (p[-7] == 0xFF && (p[-6] & 0x38) == 0x10);
}
static void dump_threads() {
    static std::vector<uint64_t> copy(32768); // 256 KiB of stack per thread, allocated before anyone is suspended
    std::vector<DWORD> tids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te{};
    te.dwSize = sizeof te;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != GetCurrentThreadId()) tids.push_back(te.th32ThreadID);
    CloseHandle(snap);
    static auto getdesc = (HRESULT(WINAPI*)(HANDLE, PWSTR*))GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription");
    lumen_log("stack dump: %zu threads", tids.size());
    for (DWORD tid : tids) {
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
        if (!h) continue;
        CONTEXT c{};
        c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        size_t n = 0;
        if (SuspendThread(h) != (DWORD)-1) { // no allocation, lock or log until ResumeThread: the thread may hold the heap lock
            MEMORY_BASIC_INFORMATION m;
            if (GetThreadContext(h, &c) && VirtualQuery((void*)c.Rsp, &m, sizeof m) && m.State == MEM_COMMIT) {
                n = std::min<size_t>(((uintptr_t)m.BaseAddress + m.RegionSize - c.Rsp) / 8, copy.size());
                memcpy(copy.data(), (void*)c.Rsp, n * 8);
            }
            ResumeThread(h);
        }
        char name[64] = "";
        PWSTR w = nullptr;
        if (getdesc && SUCCEEDED(getdesc(h, &w)) && w) { WideCharToMultiByte(CP_UTF8, 0, w, -1, name, sizeof name, nullptr, nullptr); LocalFree(w); }
        CloseHandle(h);
        lumen_log("thread %lu '%s' rip %s rdi=%llx rsi=%llx rdx=%llx", tid, name, describe((void*)c.Rip).c_str(), c.Rdi, c.Rsi, c.Rdx);
        for (size_t i = 0, shown = 0; i < n && shown < 24; i++)
            if (after_call(copy[i])) { lumen_log("  %lu #%zu sp+0x%zx %s", tid, shown++, i * 8, describe((void*)copy[i]).c_str()); }
    }
}

void runtime_init() {
    if (getenv("LUMEN_STACK_DUMP"))
        CreateThread(nullptr, 0, [](void*) -> DWORD {
            for (;; Sleep(500))
                if (GetFileAttributesA("lumen-dump-stacks") != INVALID_FILE_ATTRIBUTES) { DeleteFileA("lumen-dump-stacks"); dump_threads(); }
        }, nullptr, 0, nullptr);
    g_missing_abort = getenv("LUMEN_MISSING_ABORT") != nullptr;
    g_canary_tls_index = TlsAlloc();
    if (g_canary_tls_index >= 64) {
        lumen_log("FATAL: TlsAlloc gave index %u (>= 64, not in TEB.TlsSlots)", g_canary_tls_index);
        ExitProcess(2);
    }
    g_canary_disp = 0x1480 + 8 * g_canary_tls_index; // TEB.TlsSlots on x64
    // self-check that the slot really sits at gs:disp (Wine and Windows both should)
    TlsSetValue(g_canary_tls_index, (void*)0x5a5a1234abcdULL);
    uint64_t v;
    asm volatile("movq %%gs:(%1), %0" : "=r"(v) : "r"((uint64_t)g_canary_disp));
    lumen_log("canary TLS slot %u at gs:0x%x, self-check %s", g_canary_tls_index, g_canary_disp, v == 0x5a5a1234abcdULL ? "ok" : "FAILED");
    if (v != 0x5a5a1234abcdULL) ExitProcess(2);
    TlsSetValue(g_canary_tls_index, nullptr); // 0 on every thread unless a guest thread sets one
    AddVectoredExceptionHandler(1, veh);
    // no WER dialog / winedbg: log the last line and exit
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter([](EXCEPTION_POINTERS* ep) -> LONG {
        lumen_log("LAST: unhandled exception 0x%08lx at %s", ep->ExceptionRecord->ExceptionCode, describe(ep->ExceptionRecord->ExceptionAddress).c_str());
        TerminateProcess(GetCurrentProcess(), 0xC0DE);
        return EXCEPTION_EXECUTE_HANDLER;
    });
}

std::string lumen_describe(const void* addr) { return describe(addr); }
// Stall sampler (host_api.cpp): where the render thread is while one frame takes far too long. Same suspend-copy-resume
// as dump_threads, one thread, the first return addresses only.
static void sample_thread(HANDLE h, double stalledMs) {
    static std::vector<uint64_t> copy(8192);
    CONTEXT c{};
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    size_t n = 0;
    if (SuspendThread(h) == (DWORD)-1) return;
    MEMORY_BASIC_INFORMATION m;
    if (GetThreadContext(h, &c) && VirtualQuery((void*)c.Rsp, &m, sizeof m) && m.State == MEM_COMMIT) {
        n = std::min<size_t>(((uintptr_t)m.BaseAddress + m.RegionSize - c.Rsp) / 8, copy.size());
        memcpy(copy.data(), (void*)c.Rsp, n * 8);
    }
    ResumeThread(h);
    lumen_log("stall: frame running %.0f ms, render thread at %s", stalledMs, describe((void*)c.Rip).c_str());
    for (size_t i = 0, shown = 0; i < n && shown < 10; i++)
        if (after_call(copy[i])) lumen_log("  stall #%zu %s", shown++, describe((void*)copy[i]).c_str());
}


void lumen_stall_watch_start(std::atomic<uint64_t>* lastSwap) { // called on the render thread
    HANDLE self = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0))
        return;
    std::thread([self, lastSwap] {
        LARGE_INTEGER f, now;
        QueryPerformanceFrequency(&f);
        uint64_t sampledFor = 0;
        for (int samples = 0; samples < 40;) {
            Sleep(50);
            const uint64_t last = lastSwap->load(std::memory_order_relaxed);
            QueryPerformanceCounter(&now);
            const double ms = ((uint64_t)now.QuadPart - last) * 1000.0 / f.QuadPart;
            if (last && last != sampledFor && ms > 300) {
                sampledFor = last;
                samples++;
                sample_thread(self, ms);
            }
        }
    }).detach();
}
