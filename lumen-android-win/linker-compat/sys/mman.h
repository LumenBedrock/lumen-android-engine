// Minimal mmap emulation for the linker on Windows: anonymous memory via VirtualAlloc,
// file mappings as private copies (the linker only reads ELF headers this way).
#pragma once
#include <windows.h>
#include <io.h>
#include <stddef.h>
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_SHARED 1
#define MAP_PRIVATE 2
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define MAP_NORESERVE 0x4000
#define MAP_FAILED ((void*)-1)
#define PR_SET_VMA 0x53564d41
#define PR_SET_VMA_ANON_NAME 0
static inline void* mmap(void* addr, size_t len, int prot, int flags, int fd, long long off) {
  (void)prot;
  // shortcut: everything is RWX and MAP_FIXED just reuses committed memory, upgrade when guest mmap needs exact semantics
  void* p = (flags & MAP_FIXED) ? VirtualAlloc(addr, len, MEM_COMMIT, PAGE_EXECUTE_READWRITE)
                                : VirtualAlloc(NULL, len, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
  if (!p) return MAP_FAILED;
  if (flags & MAP_FIXED) memset(p, 0, len);
  if (!(flags & MAP_ANONYMOUS) && fd >= 0) {
    if (_lseeki64(fd, off, SEEK_SET) != off) return MAP_FAILED;
    size_t done = 0;
    while (done < len) {
      int r = _read(fd, (char*)p + done, (unsigned)(len - done > (1u << 30) ? (1u << 30) : len - done));
      if (r <= 0) break;
      done += (size_t)r;
    }
  }
  return p;
}
static inline int munmap(void* addr, size_t len) {
  // shortcut: decommit only (cannot release part of a reservation)
  return VirtualFree(addr, len, MEM_DECOMMIT) ? 0 : -1;
}
static inline int mprotect(void* addr, size_t len, int prot) { (void)addr; (void)len; (void)prot; return 0; }
static inline int madvise(void* addr, size_t len, int adv) { (void)addr; (void)len; (void)adv; return 0; }
static inline int prctl(int a, ...) { (void)a; return 0; }
