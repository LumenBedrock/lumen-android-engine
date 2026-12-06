// Shared bits of lumen-android.exe: guest ABI macro, SysV wrappers, stage log, guest errno.
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <string>
#include <unordered_map>

// Every function the Android guest calls is SysV ABI; the Windows host is MS x64.
#define GAPI __attribute__((sysv_abi))

// SysV wrapper around a host (MS ABI) function, same idea as libc-shim's armhfrewrite.h.
template <auto F, class T> struct SysvImpl;
template <auto F, class R, class... A> struct SysvImpl<F, R (*)(A...)> {
    static GAPI R call(A... a) { return F(a...); }
};
template <auto F, class R, class... A> struct SysvImpl<F, R (*)(A...) noexcept> : SysvImpl<F, R (*)(A...)> {};
template <auto F, class R, class... A> struct SysvImpl<F, R(A...)> : SysvImpl<F, R (*)(A...)> {};
template <auto F, class R, class... A> struct SysvImpl<F, R(A...) noexcept> : SysvImpl<F, R (*)(A...)> {};
#define SYSV(f) ((void*)&SysvImpl<f, decltype(f)>::call)
// overloaded host functions need their signature spelled out
#define SYSVT(f, T) ((void*)&SysvImpl<static_cast<T>(f), T>::call)

using SymbolMap = std::unordered_map<std::string, void*>;

// stage log next to the exe (lumen-android.log), one line per event, flushed
void lumen_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void lumen_log_open(const std::string& path);

// guest errno uses Linux numbering
extern "C" int* lumen_guest_errno();
void set_guest_errno_from_host(int host_errno);
int linux_errno(int host_errno);

// guest FILE* (maybe inside __sF) -> host FILE*
extern "C" FILE* lumen_host_file(void* guest_file);

// guest path -> host path (Unix-style Android paths mapped into the data folder)
std::string host_path(const char* guest_path);
extern std::string g_data_dir;   // ends with '/'
extern std::string g_game_dir;   // ends with '/'

// symbol tables per fake library
void shim_libc_symbols(SymbolMap& m);
void shim_pthread_symbols(SymbolMap& m);
void shim_android_symbols(SymbolMap& libandroid, SymbolMap& liblog, SymbolMap& libm);
void shim_net_symbols(SymbolMap& m);   // sockets, DNS, poll/select/epoll; overrides shim_libc entries

// socket fds (shim_net.cpp): shim_libc's fd functions hand these over
bool net_is_socket(int fd);
void net_close(int fd);                // before _close(fd): drops fd from epoll sets, closes its socket
void net_dup(int from, int to);
int64_t net_rw(int fd, void* b, size_t n, bool write);
int net_fcntl(int fd, int cmd, long long arg);

// runtime (win_runtime.cpp)
void runtime_init();
size_t patch_code_range(uint8_t* start, size_t len);   // canary fs->gs rewrite, returns sites patched
extern unsigned g_canary_tls_index;
