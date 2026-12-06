#pragma once
#include <io.h>
#include <stddef.h>
struct iovec { void* iov_base; size_t iov_len; };
static inline int writev(int fd, const struct iovec* v, int n) {
  int t = 0;
  for (int i = 0; i < n; i++) { int r = _write(fd, v[i].iov_base, (unsigned)v[i].iov_len); if (r < 0) return -1; t += r; }
  return t;
}
