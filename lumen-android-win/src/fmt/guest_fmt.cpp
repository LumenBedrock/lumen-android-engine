// Guest printf/scanf family. The guest passes a SysV va_list; each conversion pulls exactly one
// argument with bionic (LP64) sizes and is formatted alone by the host printf, so host and guest
// type sizes never have to agree.
#include "guest_fmt.h"
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <io.h>

#ifndef GAPI
#define GAPI __attribute__((sysv_abi))
#endif

typedef __builtin_sysv_va_list gva;   // guest va_list: pointer to the SysV __va_list_tag
#define VA(ap, T) __builtin_va_arg(ap, T)  // works in host-ABI functions too; the va_list type picks the ABI

// GCC on mingw cannot emit SEH data for a sysv_abi function with C++ cleanups (assembler error), so
// the work lives in out-of-line host functions and sysv_abi code only forwards.
#define HOST __attribute__((noinline)) static
template <auto F> struct Sysv;
template <class R, class... A, R (*F)(A...)> struct Sysv<F> {
  static GAPI R call(A... a) { return F(a...); }
};

namespace {

// Android x86_64 long double is IEEE quad, passed in one XMM register. GCC on mingw reads a
// __float128 va_arg as if passed by reference, so walk the SysV va_list tag by hand.
struct SysvTag { uint32_t gp_offset, fp_offset; char* overflow; char* regs; };
__float128 va_quad(gva ap) {
  SysvTag* t = (SysvTag*)ap;
  __float128 q;
  if (t->fp_offset <= 176 - 16) { memcpy(&q, t->regs + t->fp_offset, 16); t->fp_offset += 16; return q; }
  char* p = (char*)(((uintptr_t)t->overflow + 15) & ~(uintptr_t)15);
  memcpy(&q, p, 16);
  t->overflow = p + 16;
  return q;
}

// bionic's strings, Linux numbering
const char* linux_strerror(int e) {
  static const char* const t[] = {"Success", "Operation not permitted", "No such file or directory",
    "No such process", "Interrupted system call", "I/O error", "No such device or address",
    "Argument list too long", "Exec format error", "Bad file descriptor", "No child processes",
    "Try again", "Out of memory", "Permission denied", "Bad address", "Block device required",
    "Device or resource busy", "File exists", "Cross-device link", "No such device", "Not a directory",
    "Is a directory", "Invalid argument", "File table overflow", "Too many open files",
    "Not a typewriter", "Text file busy", "File too large", "No space left on device", "Illegal seek",
    "Read-only file system", "Too many links", "Broken pipe", "Math argument out of domain of func",
    "Math result not representable"};
  if (e >= 0 && e < 35) return t[e];
  switch (e) {  // shortcut: only the common errnos above 34, add more when a log shows "Unknown error"
    case 38: return "Function not implemented";
    case 75: return "Value too large for defined data type";
    case 84: return "Illegal byte sequence";
    case 104: return "Connection reset by peer";
    case 110: return "Connection timed out";
    case 111: return "Connection refused";
  }
  return nullptr;
}

template <class T> void put(std::string& out, const std::string& spec, T v) {
  char b[256];
  int n = __mingw_snprintf(b, sizeof b, spec.c_str(), v);
  if (n < 0) return;
  if ((size_t)n < sizeof b) { out.append(b, n); return; }
  size_t at = out.size();
  out.resize(at + n + 1);
  __mingw_snprintf(&out[at], n + 1, spec.c_str(), v);
  out.resize(at + n);
}

// precision counts bytes and never splits a character, like C's %ls
std::string utf8(const char32_t* s, int prec) {
  if (!s) return "(null)";
  std::string r;
  for (char b[4]; *s; s++) {
    int n = lumen_utf8_encode(*s, b);
    if (!n) n = lumen_utf8_encode(0xFFFD, b);
    if (prec >= 0 && r.size() + n > (size_t)prec) break;
    r.append(b, n);
  }
  return r;
}

void unsupported(const char* what, const char* fmt) {
  fprintf(stderr, "lumen fmt: %s unsupported, format \"%s\" cut there\n", what, fmt);
}

int vfmt(std::string& out, const char* f, gva ap) {
  while (*f) {
    size_t lit = strcspn(f, "%");
    out.append(f, lit);
    f += lit;
    if (!*f) break;
    const char* start = f++;
    if (*f == '%') { out += '%'; f++; continue; }
    const char* q = f;
    while (isdigit((unsigned char)*q)) q++;
    if (q != f && *q == '$') {  // shortcut: positional args are printed literally, add a pre-pass when a guest uses them
      q += strspn(q, "0123456789$-+ #'.*hlLqjzt");
      if (*q) q++;
      out.append(start, q - start);
      f = q;
      continue;
    }
    std::string fw = "%", pr;  // flags+width, ".precision"
    int prec = -1;
    for (; *f && strchr("-+ #0'", *f); f++)
      if (*f != '\'') fw += *f;  // grouping is a no-op in the C locale
    if (*f == '*') {
      int w = VA(ap, int);
      f++;
      if (w < 0) { fw += '-'; w = -w; }
      fw += std::to_string(w);
    } else {
      while (isdigit((unsigned char)*f)) fw += *f++;
    }
    if (*f == '.') {
      f++;
      if (*f == '*') { prec = VA(ap, int); f++; }
      else for (prec = 0; isdigit((unsigned char)*f); f++) prec = prec * 10 + (*f - '0');
      if (prec >= 0) pr = "." + std::to_string(prec);
    }
    char len = 0;  // 'H' = hh, 'h', 'l' = any 64-bit modifier, 'L' = long double
    for (;; f++) {
      if (*f == 'h') len = len == 'h' ? 'H' : 'h';
      else if (*f && strchr("lqjzt", *f)) len = 'l';
      else if (*f == 'L') len = 'L';
      else break;
    }
    char c = *f;
    if (!c) { out += start; break; }
    f++;
    std::string spec = fw + pr;
    switch (c) {
      case 'd': case 'i': case 'o': case 'u': case 'x': case 'X':
        if (len == 'l') put(out, spec + "ll" + c, VA(ap, int64_t));
        else put(out, spec + (len == 'H' ? "hh" : len == 'h' ? "h" : "") + c, VA(ap, int));
        break;
      case 'a': case 'A': case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
        // shortcut: quad is narrowed to the host's 80-bit long double, exact for anything a game prints
        if (len == 'L') put(out, spec + 'L' + c, (long double)va_quad(ap));
        else put(out, spec + c, VA(ap, double));
        break;
      case 'c': case 'C':
        if (c == 'c' && len != 'l') { put(out, spec + 'c', VA(ap, int)); break; }
        { char32_t w[2] = {VA(ap, uint32_t), 0}; put(out, fw + 's', utf8(w, -1).c_str()); }
        break;
      case 's': case 'S':
        if (c == 's' && len != 'l') put(out, spec + 's', VA(ap, const char*));
        else put(out, fw + 's', utf8(VA(ap, const char32_t*), prec).c_str());
        break;
      case 'p': {
        char b[24];
        __mingw_snprintf(b, sizeof b, "0x%llx", (unsigned long long)(uintptr_t)VA(ap, void*));
        put(out, fw + 's', b);
        break;
      }
      case 'm': {
        int e = *lumen_guest_errno();
        const char* m = linux_strerror(e);
        char b[32];
        if (!m) { snprintf(b, sizeof b, "Unknown error %d", e); m = b; }
        put(out, spec + 's', m);
        break;
      }
      case 'n': {
        void* p = VA(ap, void*);
        int64_t n = out.size();
        if (len == 'H') *(int8_t*)p = n;
        else if (len == 'h') *(int16_t*)p = n;
        else if (len == 'l') *(int64_t*)p = n;
        else *(int32_t*)p = n;
        break;
      }
      default: out.append(start, f - start);  // unknown conversion: print as written
    }
  }
  if (out.size() > INT_MAX) { *lumen_guest_errno() = 75; return -1; }  // EOVERFLOW
  return (int)out.size();
}

// Collects the guest's pointers into an MS x64 va_list (an array of 8-byte slots) for the host scanf.
int vscan(const char* in, FILE* fp, const char* f, gva ap) {
  const char* fmt0 = f;
  std::string hf;
  void* slot[64];
  int ns = 0;
  __float128* quad[16];  // %Lf targets, filled from host long double temps
  long double tmp[16];
  int quad_ord[16], nq = 0, ord = 0;
  while (*f) {
    if (*f != '%') { hf += *f++; continue; }
    f++;
    if (*f == '%') { hf += "%%"; f++; continue; }
    bool skip = *f == '*';
    if (skip) f++;
    std::string w;
    while (isdigit((unsigned char)*f)) w += *f++;
    if (*f == '$') { unsupported("scanf positional args", fmt0); break; }
    char len = 0;
    for (;; f++) {
      if (*f == 'h') len = len == 'h' ? 'H' : 'h';
      else if (*f && strchr("lqjzt", *f)) len = 'l';
      else if (*f == 'L') len = 'L';
      else break;
    }
    char c = *f;
    if (!c) break;
    f++;
    std::string set;
    if (c == '[') {
      const char* e = f;
      if (*e == '^') e++;
      if (*e == ']') e++;
      while (*e && *e != ']') e++;
      if (!*e) break;
      set.assign(f, e + 1 - f);
      f = e + 1;
    }
    if (skip) { hf += "%*" + w + c + set; continue; }
    std::string mod;
    if (strchr("diouxXn", c)) {
      mod = len == 'l' ? "ll" : len == 'H' ? "hh" : len == 'h' ? "h" : "";
    } else if (strchr("aAeEfFgG", c)) {
      mod = len == 'l' ? "l" : len == 'L' ? "L" : "";
    } else if (len == 'l' || c == 'S' || c == 'C') {
      // shortcut: wide %ls/%lc/%l[ in scanf, convert through a temp buffer when a guest needs it
      unsupported("scanf wide conversion", fmt0);
      break;
    }
    if (ns == 64 || (mod == "L" && nq == 16)) { unsupported("scanf with this many arguments", fmt0); break; }
    void* p = VA(ap, void*);
    if (mod == "L") { quad[nq] = (__float128*)p; quad_ord[nq] = ord; p = &tmp[nq++]; }
    if (c != 'n') ord++;
    slot[ns++] = p;
    hf += "%" + w + mod + c + set;
  }
  int r = fp ? __mingw_vfscanf(fp, hf.c_str(), (va_list)slot) : __mingw_vsscanf(in, hf.c_str(), (va_list)slot);
  for (int i = 0; i < nq; i++)
    if (quad_ord[i] < r) *quad[i] = tmp[i];  // only conversions scanf actually assigned
  return r;
}

int write_host(FILE* fp, const std::string& s, int r) {
  if (r < 0) return r;
  if (!fp) { *lumen_guest_errno() = 9; return -1; }  // EBADF
  return fwrite(s.data(), 1, s.size(), fp) == s.size() ? r : -1;
}

[[noreturn]] void fortify_fatal(const char* fn) {
  fprintf(stderr, "FORTIFY: %s: prevented write past end of buffer\n", fn);
  abort();
}

}  // namespace

HOST int h_vsnprintf(char* b, size_t n, const char* f, gva ap) {
  std::string s;
  int r = vfmt(s, f, ap);
  if (n) {
    size_t k = s.size() < n ? s.size() : n - 1;
    memcpy(b, s.data(), k);
    b[k] = 0;
  }
  return r;
}
HOST int h_vsprintf(char* b, const char* f, gva ap) { return h_vsnprintf(b, SIZE_MAX, f, ap); }
HOST int h_vasprintf(char** o, const char* f, gva ap) {
  std::string s;
  int r = vfmt(s, f, ap);
  if (r < 0) return r;
  *o = (char*)lumen_guest_malloc(s.size() + 1);
  if (!*o) { *lumen_guest_errno() = 12; return -1; }
  memcpy(*o, s.c_str(), s.size() + 1);
  return r;
}
HOST int h_vfprintf(void* fp, const char* f, gva ap) {
  std::string s;
  int r = vfmt(s, f, ap);
  return write_host(lumen_host_file(fp), s, r);
}
HOST int h_vprintf(const char* f, gva ap) {
  std::string s;
  int r = vfmt(s, f, ap);
  return write_host(stdout, s, r);
}
HOST int h_vdprintf(int fd, const char* f, gva ap) {
  std::string s;
  int r = vfmt(s, f, ap);
  // shortcut: the guest fd is used as a host CRT fd, right for 0-2; map it once fds get a shared table
  return r < 0 || _write(fd, s.data(), s.size()) == (int)s.size() ? r : -1;
}
HOST int h___vsnprintf_chk(char* b, size_t n, int, size_t bufsz, const char* f, gva ap) {
  if (n > bufsz) fortify_fatal("vsnprintf");
  return h_vsnprintf(b, n, f, ap);
}
HOST int h___vsprintf_chk(char* b, int, size_t bufsz, const char* f, gva ap) {
  int r = h_vsnprintf(b, bufsz, f, ap);
  if (r >= 0 && (size_t)r >= bufsz) fortify_fatal("vsprintf");
  return r;
}
HOST int h_vsscanf(const char* s, const char* f, gva ap) { return vscan(s, nullptr, f, ap); }
HOST int h_vfscanf(void* fp, const char* f, gva ap) {
  FILE* h = lumen_host_file(fp);
  if (!h) { *lumen_guest_errno() = 9; return -1; }
  return vscan(nullptr, h, f, ap);
}
HOST int h_vscanf(const char* f, gva ap) { return vscan(nullptr, stdin, f, ap); }

// UTF-32 format -> UTF-8, narrow core, back to UTF-32. %s stays narrow and %ls UTF-32, as in C.
HOST int h_vswprintf(char32_t* b, size_t n, const char32_t* f, gva ap) {
  std::string f8, s;
  for (char e[4]; *f; f++) f8.append(e, lumen_utf8_encode(*f, e));
  if (vfmt(s, f8.c_str(), ap) < 0) return -1;
  std::u32string w = lumen_utf8_to_u32(s.data(), s.size());
  if (n) {
    size_t k = w.size() < n ? w.size() : n - 1;
    memcpy(b, w.data(), k * sizeof(char32_t));
    b[k] = 0;
  }
  if (w.size() >= n) { *lumen_guest_errno() = 75; return -1; }  // EOVERFLOW, like bionic
  return (int)w.size();
}

extern "C" {

#define VARIADIC(call) { gva ap; __builtin_sysv_va_start(ap, f); int r = call; __builtin_sysv_va_end(ap); return r; }
GAPI static int g_snprintf(char* b, size_t n, const char* f, ...) VARIADIC(h_vsnprintf(b, n, f, ap))
GAPI static int g_sprintf(char* b, const char* f, ...) VARIADIC(h_vsprintf(b, f, ap))
GAPI static int g_asprintf(char** o, const char* f, ...) VARIADIC(h_vasprintf(o, f, ap))
GAPI static int g_printf(const char* f, ...) VARIADIC(h_vprintf(f, ap))
GAPI static int g_fprintf(void* fp, const char* f, ...) VARIADIC(h_vfprintf(fp, f, ap))
GAPI static int g_dprintf(int fd, const char* f, ...) VARIADIC(h_vdprintf(fd, f, ap))
GAPI static int g___snprintf_chk(char* b, size_t n, int fl, size_t bs, const char* f, ...) VARIADIC(h___vsnprintf_chk(b, n, fl, bs, f, ap))
GAPI static int g___sprintf_chk(char* b, int fl, size_t bs, const char* f, ...) VARIADIC(h___vsprintf_chk(b, fl, bs, f, ap))
GAPI static int g_sscanf(const char* s, const char* f, ...) VARIADIC(h_vsscanf(s, f, ap))
GAPI static int g_fscanf(void* fp, const char* f, ...) VARIADIC(h_vfscanf(fp, f, ap))
GAPI static int g_scanf(const char* f, ...) VARIADIC(h_vscanf(f, ap))
GAPI static int g_swprintf(char32_t* b, size_t n, const char32_t* f, ...) VARIADIC(h_vswprintf(b, n, f, ap))

}  // extern "C"

void lumen_fmt_add_symbols(void (*add)(const char* name, void* fn)) {
#define G(n) add(#n, (void*)g_##n);
#define H(n) add(#n, (void*)&Sysv<h_##n>::call);
  G(snprintf) H(vsnprintf) G(sprintf) H(vsprintf) G(asprintf) H(vasprintf) G(printf) H(vprintf)
  G(fprintf) H(vfprintf) G(dprintf) H(vdprintf) G(__snprintf_chk) H(__vsnprintf_chk)
  G(__sprintf_chk) H(__vsprintf_chk) G(sscanf) H(vsscanf) G(fscanf) H(vfscanf) G(scanf) H(vscanf)
  G(swprintf) H(vswprintf)
#undef G
#undef H
  lumen_wchar_add_symbols(add);
}
