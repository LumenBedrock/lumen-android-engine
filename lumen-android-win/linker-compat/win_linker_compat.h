// Windows (MinGW-w64) replacements for the POSIX bits the bionic linker uses.
#pragma once
#define DEF_WEAK(a)
#define __BIONIC_ALIGN(__value, __alignment) (((__value) + (__alignment)-1) & ~((__alignment)-1))
#define __predict_true(exp) __builtin_expect((exp) != 0, 1)
#define __predict_false(exp) __builtin_expect((exp) != 0, 0)
#define __LIBC_HIDDEN__
#ifndef __LP64__
#define __LP64__ 1 // bionic's ElfW() picks Elf64 on __LP64__; Win64 is LLP64 but the guest is LP64
#endif
#include <stdint.h>
#include <stdio.h>
#include <errno.h>
#include <io.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <libgen.h>
#define gettid() 0
#define __assert __loader_assert
#ifdef __cplusplus
extern "C" {
#endif
void __loader_assert(const char* file, int line, const char* msg);
size_t strlcpy(char* dst, const char* src, size_t dsize);
size_t strlcat(char* dst, const char* src, size_t dsize);
#ifdef __cplusplus
}
#endif
#define TEMP_FAILURE_RETRY(exp) ({ __typeof__(exp) _rc; do { _rc = (exp); } while (_rc == -1 && errno == EINTR); _rc; })
#define fopen64 fopen
#define mmap64 mmap
#define O_CLOEXEC 0
#ifndef S_ISLNK
#define S_ISLNK(m) 0
#endif
#ifndef S_ISSOCK
#define S_ISSOCK(m) 0
#endif
#define PAGE_START(x) ((x) & PAGE_MASK)
#define PAGE_OFFSET(x) ((x) & ~PAGE_MASK)
#define PAGE_END(x) PAGE_START((x) + (PAGE_SIZE-1))
static inline char* win_stpcpy(char* to, const char* from) { for (; (*to = *from) != '\0'; ++from, ++to); return to; }
#define stpcpy win_stpcpy
#include "sys/mman.h"
static inline ssize_t pread64(int fd, void* buf, size_t n, off64_t off) {
  if (_lseeki64(fd, off, SEEK_SET) != off) return -1;
  return _read(fd, buf, (unsigned)n);
}
#define pread pread64
static inline char* realpath(const char* p, char* out) {
  char* r = _fullpath(out, p, 256);
  for (char* c = r; c && *c; c++) if (*c == '\\') *c = '/'; // one spelling for library identity
  return r;
}
// MinGW's stat has no inode: give the linker a stable file identity so one file loads once, whatever path spelling
static inline int lumen_linker_fstat(int fd, struct stat* st) {
  int r = fstat(fd, st);
  BY_HANDLE_FILE_INFORMATION i;
  if (!r && GetFileInformationByHandle((HANDLE)_get_osfhandle(fd), &i)) {
    st->st_dev = i.nFileIndexLow;
    st->st_ino = (unsigned short)(1 + (i.dwVolumeSerialNumber ^ i.nFileIndexHigh) % 0xfffe); // the linker ignores st_ino == 0
  }
  return r;
}
#define fstat lumen_linker_fstat
static inline int getpagesize(void) { return 4096; }
#define basename(name) basename((char*)(name))
#ifdef __cplusplus
#include <atomic>
using std::atomic_int;
#endif
#define powerof2(x) ((((x) - 1) & (x)) == 0)
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP PTHREAD_RECURSIVE_MUTEX_INITIALIZER
// no /proc/self/fd: the linker then keeps the path it was given
static inline ssize_t readlink(const char* p, char* b, size_t n) { (void)p; (void)b; (void)n; errno = ENOENT; return -1; }
