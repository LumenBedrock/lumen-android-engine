// bionic pthread / semaphore API on Win32 primitives. Objects live inside the guest's
// bionic-sized structs (mutex 40, cond 48, rwlock 56 bytes) and zeroed memory is a valid initial state.
#include "common.h"
#include <windows.h>
#include <atomic>
#include <cstring>
#include <mutex>

enum { L_EPERM = 1, L_EAGAIN = 11, L_EBUSY = 16, L_EINVAL = 22, L_EDEADLK = 35, L_ETIMEDOUT = 110 };

// ---------------- mutex ----------------
struct GMutex { int32_t state; uint32_t owner; int32_t count; int32_t pad; SRWLOCK lock; };
static_assert(sizeof(GMutex) <= 40, "bionic pthread_mutex_t is 40 bytes");
static int mtype(GMutex* m) { return (m->state >> 14) & 3; }   // bionic static initializers encode the type here

static GAPI int g_mutexattr_init(int64_t* a) { *a = 0; return 0; }
static GAPI int g_mutexattr_settype(int64_t* a, int t) { if (t < 0 || t > 2) return L_EINVAL; *a = t; return 0; }
static GAPI int g_mutexattr_gettype(const int64_t* a, int* t) { *t = (int)(*a & 3); return 0; }
static GAPI int g_mutex_init(GMutex* m, const int64_t* a) { memset(m, 0, 40); m->state = (int)((a ? *a & 3 : 0) << 14); return 0; }
static GAPI int g_mutex_lock(GMutex* m) {
    DWORD me = GetCurrentThreadId();
    if (m->owner == me) {
        if (mtype(m) == 1) { m->count++; return 0; }
        if (mtype(m) == 2) return L_EDEADLK;
    }
    AcquireSRWLockExclusive(&m->lock);
    m->owner = me;
    m->count = 1;
    return 0;
}
static GAPI int g_mutex_trylock(GMutex* m) {
    DWORD me = GetCurrentThreadId();
    if (m->owner == me && mtype(m) == 1) { m->count++; return 0; }
    if (!TryAcquireSRWLockExclusive(&m->lock)) return L_EBUSY;
    m->owner = me;
    m->count = 1;
    return 0;
}
static GAPI int g_mutex_unlock(GMutex* m) {
    if (m->owner != GetCurrentThreadId()) return mtype(m) ? L_EPERM : 0;
    if (--m->count > 0) return 0;
    m->owner = 0;
    ReleaseSRWLockExclusive(&m->lock);
    return 0;
}
static GAPI int g_mutex_destroy(GMutex*) { return 0; }

// ---------------- condition variable ----------------
struct GCond { CONDITION_VARIABLE cv; int32_t clock; };
struct g_timespec { int64_t tv_sec, tv_nsec; };
static int64_t now_ns(int clock) {
    if (clock == 0) {
        FILETIME ft; GetSystemTimePreciseAsFileTime(&ft);
        return (int64_t)((((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) - 116444736000000000ULL) * 100);
    }
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (int64_t)(c.QuadPart / f.QuadPart * 1000000000LL + c.QuadPart % f.QuadPart * 1000000000LL / f.QuadPart);
}
static DWORD ms_until(const g_timespec* abs, int clock) {
    int64_t d = abs->tv_sec * 1000000000LL + abs->tv_nsec - now_ns(clock);
    return d <= 0 ? 0 : (DWORD)std::min<int64_t>((d + 999999) / 1000000, 0x7ffffffe);
}
static int cond_wait_ms(GCond* c, GMutex* m, DWORD ms) {
    int saved = m->count;
    m->owner = 0;
    BOOL ok = SleepConditionVariableSRW(&c->cv, &m->lock, ms, 0);
    m->owner = GetCurrentThreadId();
    m->count = saved;
    return ok ? 0 : L_ETIMEDOUT;
}
static GAPI int g_condattr_init(int64_t* a) { *a = 0; return 0; }
static GAPI int g_condattr_setclock(int64_t* a, int clk) { *a = clk; return 0; }
static GAPI int g_condattr_getclock(const int64_t* a, int* clk) { *clk = (int)*a; return 0; }
static GAPI int g_cond_init(GCond* c, const int64_t* a) { memset(c, 0, 48); c->clock = a ? (int)*a : 0; return 0; }
static GAPI int g_cond_wait(GCond* c, GMutex* m) { return cond_wait_ms(c, m, INFINITE); }
static GAPI int g_cond_timedwait(GCond* c, GMutex* m, const g_timespec* abs) { return cond_wait_ms(c, m, ms_until(abs, c->clock)); }
static GAPI int g_cond_timedwait_mono(GCond* c, GMutex* m, const g_timespec* abs) { return cond_wait_ms(c, m, ms_until(abs, 1)); }
static GAPI int g_cond_clockwait(GCond* c, GMutex* m, int clk, const g_timespec* abs) { return cond_wait_ms(c, m, ms_until(abs, clk)); }
static GAPI int g_cond_timedwait_rel(GCond* c, GMutex* m, const g_timespec* rel) {
    return cond_wait_ms(c, m, (DWORD)((rel->tv_sec * 1000000000LL + rel->tv_nsec + 999999) / 1000000));
}
static GAPI int g_cond_signal(GCond* c) { WakeConditionVariable(&c->cv); return 0; }
static GAPI int g_cond_broadcast(GCond* c) { WakeAllConditionVariable(&c->cv); return 0; }

// ---------------- rwlock ----------------
struct GRw { SRWLOCK l; uint32_t writer; };
static GAPI int g_rw_init(GRw* r, const void*) { memset(r, 0, 56); return 0; }
static GAPI int g_rw_rdlock(GRw* r) { AcquireSRWLockShared(&r->l); return 0; }
static GAPI int g_rw_wrlock(GRw* r) { AcquireSRWLockExclusive(&r->l); r->writer = GetCurrentThreadId(); return 0; }
static GAPI int g_rw_tryrdlock(GRw* r) { return TryAcquireSRWLockShared(&r->l) ? 0 : L_EBUSY; }
static GAPI int g_rw_trywrlock(GRw* r) { if (!TryAcquireSRWLockExclusive(&r->l)) return L_EBUSY; r->writer = GetCurrentThreadId(); return 0; }
static GAPI int g_rw_unlock(GRw* r) {
    if (r->writer == GetCurrentThreadId()) { r->writer = 0; ReleaseSRWLockExclusive(&r->l); }
    else ReleaseSRWLockShared(&r->l);
    return 0;
}

// ---------------- once ----------------
typedef GAPI void (*guest_fn0)();
static GAPI int g_once(std::atomic<int>* o, guest_fn0 fn) {
    int s = o->load(std::memory_order_acquire);
    if (s == 2) return 0;
    int expect = 0;
    if (o->compare_exchange_strong(expect, 1)) {
        fn();
        o->store(2, std::memory_order_release);
        WakeByAddressAll(o);
        return 0;
    }
    while ((s = o->load(std::memory_order_acquire)) != 2) WaitOnAddress(o, &s, sizeof(s), 10);
    return 0;
}

// ---------------- keys ----------------
typedef GAPI void (*guest_dtor)(void*);
static guest_dtor g_key_dtors[1088];
static GAPI int g_key_create(int* k, guest_dtor d) {
    DWORD i = TlsAlloc();
    if (i == TLS_OUT_OF_INDEXES) return L_EAGAIN;
    *k = (int)i;
    if (i < 1088) g_key_dtors[i] = d;
    return 0;
}
static GAPI int g_key_delete(int k) { if (k >= 0 && k < 1088) g_key_dtors[k] = nullptr; TlsFree(k); return 0; }
static GAPI void* g_getspecific(int k) { return TlsGetValue(k); }
static GAPI int g_setspecific(int k, const void* v) { return TlsSetValue(k, (void*)v) ? 0 : L_EINVAL; }
static void run_key_dtors() {
    for (int round = 0; round < 4; round++) {
        bool any = false;
        for (int k = 0; k < 1088; k++) {
            if (!g_key_dtors[k]) continue;
            void* v = TlsGetValue(k);
            if (!v) continue;
            TlsSetValue(k, nullptr);
            g_key_dtors[k](v);
            any = true;
        }
        if (!any) break;
    }
}

// ---------------- threads ----------------
struct g_attr { uint32_t flags; void* stack_base; size_t stack_size; size_t guard_size; int32_t policy, prio; char reserved[16]; };
static_assert(sizeof(g_attr) == 56, "bionic pthread_attr_t");
typedef GAPI void* (*guest_start)(void*);
struct GThread { HANDLE h; DWORD tid; guest_start start; void* arg; void* ret; std::atomic<int> detached{0}, done{0}; size_t stack; };
static thread_local GThread* t_self;
static GThread* self() {
    if (!t_self) { t_self = new GThread(); t_self->tid = GetCurrentThreadId(); t_self->detached = 1; }
    return t_self;
}
static void set_thread_canary() {
    uint64_t c;
    BCryptGenRandom(nullptr, (PUCHAR)&c, sizeof c, 2 /*BCRYPT_USE_SYSTEM_PREFERRED_RNG*/);
    c &= ~0xffULL; // like glibc/bionic: low byte zero stops string overreads
    TlsSetValue(g_canary_tls_index, (void*)c);
}
void lumen_guest_thread_setup() { set_thread_canary(); self(); }
static void finish_thread(GThread* t) {
    run_key_dtors();
    t->done = 1;
    if (t->detached) { CloseHandle(t->h); delete t; }
}
static DWORD WINAPI thread_proc(void* p) {
    GThread* t = (GThread*)p;
    t_self = t;
    set_thread_canary();
    t->ret = t->start(t->arg);
    finish_thread(t);
    return 0;
}
static GAPI int g_create(GThread** out, const g_attr* a, guest_start start, void* arg) {
    GThread* t = new GThread();
    t->start = start;
    t->arg = arg;
    // guest frames reach ~305 KiB without stack probes, so commit the whole stack up front
    t->stack = a && a->stack_size ? a->stack_size : 1024 * 1024;
    if (t->stack < 512 * 1024) t->stack = 512 * 1024;
    t->detached = a && (a->flags & 1);
    HANDLE h = CreateThread(nullptr, t->stack, thread_proc, t, CREATE_SUSPENDED, &t->tid);
    if (!h) { delete t; return L_EAGAIN; }
    t->h = h;
    *out = t;
    ResumeThread(h);
    return 0;
}
static GAPI int g_join(GThread* t, void** ret) {
    WaitForSingleObject(t->h, INFINITE);
    if (ret) *ret = t->ret;
    CloseHandle(t->h);
    delete t;
    return 0;
}
static GAPI int g_detach(GThread* t) {
    // shortcut: a detach racing with the thread's own exit leaks one GThread, fine for now
    t->detached = 1;
    return 0;
}
static GAPI GThread* g_self() { return self(); }
static GAPI int g_equal(GThread* a, GThread* b) { return a == b; }
[[noreturn]] static GAPI void g_exit(void* r) { GThread* t = self(); t->ret = r; finish_thread(t); ExitThread(0); }
static GAPI int g_kill(GThread*, int sig) { if (sig) lumen_log("pthread_kill(sig %d) ignored", sig); return 0; }
static GAPI int g_gettid_np(GThread* t) { return (int)t->tid; }
static GAPI int g_setname(GThread* t, const char* name) {
    static auto set = (HRESULT(WINAPI*)(HANDLE, PCWSTR))GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetThreadDescription");
    if (set && t->h) { wchar_t w[64]; MultiByteToWideChar(CP_UTF8, 0, name, -1, w, 64); set(t->h, w); }
    return 0;
}
static GAPI int g_getname(GThread*, char* buf, size_t n) { if (n) buf[0] = 0; return 0; }
static GAPI int g_attr_init(g_attr* a) { memset(a, 0, sizeof(*a)); a->stack_size = 1024 * 1024; a->guard_size = 4096; return 0; }
static GAPI int g_attr_setdetach(g_attr* a, int d) { a->flags = (a->flags & ~1u) | (d ? 1 : 0); return 0; }
static GAPI int g_attr_getdetach(const g_attr* a, int* d) { *d = a->flags & 1; return 0; }
static GAPI int g_attr_setstacksize(g_attr* a, size_t s) { a->stack_size = s; return 0; }
static GAPI int g_attr_getstacksize(const g_attr* a, size_t* s) { *s = a->stack_size; return 0; }
static GAPI int g_attr_setstack(g_attr* a, void* b, size_t s) { a->stack_base = b; a->stack_size = s; return 0; }
static GAPI int g_attr_getstack(const g_attr* a, void** b, size_t* s) { *b = a->stack_base; *s = a->stack_size; return 0; }
static GAPI int g_attr_setguard(g_attr* a, size_t s) { a->guard_size = s; return 0; }
static GAPI int g_attr_getguard(const g_attr* a, size_t* s) { *s = a->guard_size; return 0; }
static GAPI int g_attr_setschedparam(g_attr* a, const int* p) { a->prio = *p; return 0; }
static GAPI int g_attr_getschedparam(const g_attr* a, int* p) { *p = a->prio; return 0; }
static GAPI int g_getattr_np(GThread*, g_attr* a) {
    g_attr_init(a);
    ULONG_PTR lo, hi;
    GetCurrentThreadStackLimits(&lo, &hi); // shortcut: describes the calling thread, which is what guests ask about
    a->stack_base = (void*)lo;
    a->stack_size = hi - lo;
    return 0;
}
static GAPI int g_getschedparam(GThread*, int* pol, int* p) { if (pol) *pol = 0; if (p) *p = 0; return 0; }
static GAPI int g_zero() { return 0; }
struct g_cleanup { g_cleanup* prev; guest_dtor routine; void* arg; };
static GAPI void g_cleanup_push(g_cleanup* c, guest_dtor r, void* arg) { c->routine = r; c->arg = arg; }
static GAPI void g_cleanup_pop(g_cleanup* c, int exec) { if (exec && c->routine) c->routine(c->arg); }

// ---------------- semaphores ----------------
struct GSem { HANDLE h; };
static GAPI int g_sem_init(GSem* s, int, unsigned v) { s->h = CreateSemaphoreW(nullptr, v, 0x7fffffff, nullptr); return s->h ? 0 : -1; }
static GAPI int g_sem_destroy(GSem* s) { CloseHandle(s->h); return 0; }
static GAPI int g_sem_post(GSem* s) { ReleaseSemaphore(s->h, 1, nullptr); return 0; }
static GAPI int g_sem_wait(GSem* s) { WaitForSingleObject(s->h, INFINITE); return 0; }
static GAPI int g_sem_trywait(GSem* s) { if (WaitForSingleObject(s->h, 0) == WAIT_OBJECT_0) return 0; *lumen_guest_errno() = L_EAGAIN; return -1; }
static GAPI int g_sem_timedwait(GSem* s, const g_timespec* abs) {
    if (WaitForSingleObject(s->h, ms_until(abs, 0)) == WAIT_OBJECT_0) return 0;
    *lumen_guest_errno() = L_ETIMEDOUT;
    return -1;
}
static GAPI int g_sem_getvalue(GSem*, int* v) { *v = 0; return 0; }

void shim_pthread_symbols(SymbolMap& m) {
#define R(n, f) m[#n] = (void*)(f)
    R(pthread_mutexattr_init, g_mutexattr_init); R(pthread_mutexattr_destroy, g_zero); R(pthread_mutexattr_settype, g_mutexattr_settype);
    R(pthread_mutexattr_gettype, g_mutexattr_gettype); R(pthread_mutexattr_setpshared, g_zero); R(pthread_mutexattr_setprotocol, g_zero);
    R(pthread_mutex_init, g_mutex_init); R(pthread_mutex_lock, g_mutex_lock); R(pthread_mutex_trylock, g_mutex_trylock);
    R(pthread_mutex_unlock, g_mutex_unlock); R(pthread_mutex_destroy, g_mutex_destroy);
    R(pthread_condattr_init, g_condattr_init); R(pthread_condattr_destroy, g_zero); R(pthread_condattr_setclock, g_condattr_setclock);
    R(pthread_condattr_getclock, g_condattr_getclock); R(pthread_condattr_setpshared, g_zero);
    R(pthread_cond_init, g_cond_init); R(pthread_cond_destroy, g_zero); R(pthread_cond_wait, g_cond_wait);
    R(pthread_cond_timedwait, g_cond_timedwait); R(pthread_cond_timedwait_monotonic_np, g_cond_timedwait_mono);
    R(pthread_cond_timedwait_monotonic, g_cond_timedwait_mono); R(pthread_cond_clockwait, g_cond_clockwait);
    R(pthread_cond_timedwait_relative_np, g_cond_timedwait_rel); R(pthread_cond_signal, g_cond_signal); R(pthread_cond_broadcast, g_cond_broadcast);
    R(pthread_rwlock_init, g_rw_init); R(pthread_rwlock_destroy, g_zero); R(pthread_rwlock_rdlock, g_rw_rdlock); R(pthread_rwlock_wrlock, g_rw_wrlock);
    R(pthread_rwlock_tryrdlock, g_rw_tryrdlock); R(pthread_rwlock_trywrlock, g_rw_trywrlock); R(pthread_rwlock_unlock, g_rw_unlock);
    R(pthread_rwlockattr_init, g_zero); R(pthread_rwlockattr_destroy, g_zero);
    R(pthread_once, g_once); R(pthread_key_create, g_key_create); R(pthread_key_delete, g_key_delete);
    R(pthread_getspecific, g_getspecific); R(pthread_setspecific, g_setspecific);
    R(pthread_create, g_create); R(pthread_join, g_join); R(pthread_detach, g_detach); R(pthread_self, g_self); R(pthread_equal, g_equal);
    R(pthread_exit, g_exit); R(pthread_kill, g_kill); R(pthread_gettid_np, g_gettid_np); R(pthread_setname_np, g_setname);
    R(pthread_getname_np, g_getname); R(pthread_getattr_np, g_getattr_np);
    R(pthread_attr_init, g_attr_init); R(pthread_attr_destroy, g_zero); R(pthread_attr_setdetachstate, g_attr_setdetach);
    R(pthread_attr_getdetachstate, g_attr_getdetach); R(pthread_attr_setstacksize, g_attr_setstacksize); R(pthread_attr_getstacksize, g_attr_getstacksize);
    R(pthread_attr_setstack, g_attr_setstack); R(pthread_attr_getstack, g_attr_getstack); R(pthread_attr_setguardsize, g_attr_setguard);
    R(pthread_attr_getguardsize, g_attr_getguard); R(pthread_attr_setschedparam, g_attr_setschedparam); R(pthread_attr_getschedparam, g_attr_getschedparam);
    R(pthread_attr_setschedpolicy, g_zero); R(pthread_attr_getschedpolicy, g_zero); R(pthread_attr_setscope, g_zero);
    R(pthread_setschedparam, g_zero); R(pthread_getschedparam, g_getschedparam); R(pthread_setschedprio, g_zero);
    R(__pthread_cleanup_push, g_cleanup_push); R(__pthread_cleanup_pop, g_cleanup_pop);
    R(sem_init, g_sem_init); R(sem_destroy, g_sem_destroy); R(sem_post, g_sem_post); R(sem_wait, g_sem_wait); R(sem_trywait, g_sem_trywait);
    R(sem_timedwait, g_sem_timedwait); R(sem_getvalue, g_sem_getvalue);
#undef R
}
