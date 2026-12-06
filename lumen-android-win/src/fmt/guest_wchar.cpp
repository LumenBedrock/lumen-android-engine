// Guest wide-char family: bionic wchar_t is UTF-32, the only multibyte encoding is UTF-8
// ("C.UTF-8"), locale_t arguments are ignored. mbstate_t (8 bytes) holds the bytes of an
// unfinished UTF-8 sequence; all zero is the initial state.
#include "guest_fmt.h"
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <windows.h>

#ifndef GAPI
#define GAPI __attribute__((sysv_abi))
#endif

typedef uint32_t wint;  // bionic wint_t
const wint WEOF_ = 0xFFFFFFFF;
typedef std::char_traits<char32_t> T;

namespace {

size_t ilseq(unsigned char* st) {
  if (st) memset(st, 0, 4);
  *lumen_guest_errno() = 84;  // EILSEQ
  return (size_t)-1;
}

size_t mbr(char32_t* pwc, const char* s, size_t n, unsigned char* st) {
  if (!s) { s = ""; n = 1; pwc = nullptr; }
  if (!n) return (size_t)-2;
  unsigned char b[4];
  size_t have = 0, used = 0;
  while (have < 4 && st[have]) { b[have] = st[have]; have++; }  // lead and continuation bytes are never 0
  unsigned char lead = have ? b[0] : (unsigned char)s[0];
  if (!have && lead < 0x80) {
    if (pwc) *pwc = lead;
    return lead != 0;
  }
  size_t len = lead >= 0xC2 && lead <= 0xDF ? 2 : lead >= 0xE0 && lead <= 0xEF ? 3 : lead >= 0xF0 && lead <= 0xF4 ? 4 : 0;
  if (!len) return ilseq(st);
  while (have < len && used < n) {
    unsigned char c = s[used++];
    if (have) {
      if ((c & 0xC0) != 0x80) return ilseq(st);
      // overlong forms, UTF-16 surrogates and code points above U+10FFFF show in the 2nd byte
      if (have == 1 && ((lead == 0xE0 && c < 0xA0) || (lead == 0xED && c > 0x9F) ||
                        (lead == 0xF0 && c < 0x90) || (lead == 0xF4 && c > 0x8F)))
        return ilseq(st);
    }
    b[have++] = c;
  }
  if (have < len) { memcpy(st, b, have); return (size_t)-2; }
  char32_t wc = b[0] & (0x7F >> len);
  for (size_t i = 1; i < len; i++) wc = wc << 6 | (b[i] & 0x3F);
  memset(st, 0, 4);
  if (pwc) *pwc = wc;
  return used;
}

// one byte per character keeps endptr math trivial; non-ASCII never belongs to a number
std::string ascii(const char32_t* s) {
  std::string r;
  for (; *s; s++) r += *s < 0x80 ? (char)*s : '\x7f';
  return r;
}
// noinline: GCC on mingw cannot emit SEH data for C++ cleanups inside sysv_abi callers
template <class R, class F> __attribute__((noinline)) R wnum(const char32_t* s, char32_t** end, F parse) {
  std::string a = ascii(s);
  char* e;
  errno = 0;
  R r = parse(a.c_str(), &e);
  if (errno) *lumen_guest_errno() = errno;  // ERANGE 34 and EINVAL 22 match Linux
  if (end) *end = (char32_t*)s + (e - a.c_str());
  return r;
}

enum { ALNUM = 1, ALPHA, BLANK, CNTRL, DIGIT, GRAPH, LOWER, PRINT, PUNCT, SPACE, UPPER, XDIGIT };
const char* const class_names[] = {"", "alnum", "alpha", "blank", "cntrl", "digit", "graph",
                                   "lower", "print", "punct", "space", "upper", "xdigit"};

int wclass(wint c, int64_t k) {
  if (k < ALNUM || k > XDIGIT) return 0;
  if (c < 0x80) {
    static int (*const f[])(int) = {nullptr, isalnum, isalpha, isblank, iscntrl, isdigit, isgraph,
                                    islower, isprint, ispunct, isspace, isupper, isxdigit};
    return f[k](c) != 0;
  }
  if (c >= 0x110000 || k == DIGIT || k == XDIGIT) return 0;  // bionic digits are ASCII only
  // shortcut: outside the BMP every code point counts as a printable letter, add a table if it matters
  if (c >= 0x10000) return k == ALNUM || k == ALPHA || k == GRAPH || k == PRINT;
  WORD t = 0;
  wchar_t w = (wchar_t)c;
  GetStringTypeW(CT_CTYPE1, &w, 1, &t);
  switch (k) {
    case ALNUM: return (t & (C1_ALPHA | C1_DIGIT)) != 0;
    case ALPHA: return (t & C1_ALPHA) != 0;
    case BLANK: return (t & C1_BLANK) != 0;
    case CNTRL: return (t & C1_CNTRL) != 0;
    case GRAPH: return (t & C1_DEFINED) && !(t & (C1_SPACE | C1_CNTRL));
    case LOWER: return (t & C1_LOWER) != 0;
    case PRINT: return (t & C1_DEFINED) && !(t & C1_CNTRL);
    case PUNCT: return (t & C1_PUNCT) != 0;
    case SPACE: return (t & C1_SPACE) != 0;
    case UPPER: return (t & C1_UPPER) != 0;
  }
  return 0;
}

wint casemap(wint c, DWORD how) {
  if (c < 0x80) return how == LCMAP_LOWERCASE ? tolower(c) : toupper(c);
  if (c >= 0x10000) return c;  // shortcut: no case mapping outside the BMP (Deseret, Adlam), upgrade with a table
  wchar_t in = (wchar_t)c, out = in;
  return LCMapStringW(LOCALE_INVARIANT, how, &in, 1, &out, 1) == 1 ? out : c;
}

}  // namespace

int lumen_utf8_encode(char32_t c, char* o) {
  if (c < 0x80) { o[0] = (char)c; return 1; }
  if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 0x3F)); return 2; }
  if ((c >= 0xD800 && c < 0xE000) || c >= 0x110000) return 0;
  int n = c < 0x10000 ? 3 : 4;
  o[0] = (char)(n == 3 ? 0xE0 | c >> 12 : 0xF0 | c >> 18);
  for (int i = n - 1; i > 0; i--, c >>= 6) o[i] = (char)(0x80 | (c & 0x3F));
  return n;
}

std::u32string lumen_utf8_to_u32(const char* s, size_t n) {
  std::u32string r;
  unsigned char st[8] = {};
  int saved = *lumen_guest_errno();  // bad bytes are replaced, not reported
  while (n) {
    char32_t c;
    size_t k = mbr(&c, s, n, st);
    if (k > 4) { memset(st, 0, sizeof st); c = 0xFFFD; k = 1; }
    else if (!k) k = 1;  // embedded NUL
    r += c;
    s += k;
    n -= k;
  }
  *lumen_guest_errno() = saved;
  return r;
}

extern "C" {

GAPI static size_t g_wcslen(const char32_t* s) { return T::length(s); }
GAPI static size_t g_wcsnlen(const char32_t* s, size_t n) { size_t i = 0; while (i < n && s[i]) i++; return i; }
GAPI static int g_wcscmp(const char32_t* a, const char32_t* b) {
  while (*a && *a == *b) a++, b++;
  return *a < *b ? -1 : *a > *b;
}
GAPI static int g_wcsncmp(const char32_t* a, const char32_t* b, size_t n) {
  for (; n; a++, b++, n--)
    if (*a != *b || !*a) return *a < *b ? -1 : *a > *b;
  return 0;
}
GAPI static char32_t* g_wcscpy(char32_t* d, const char32_t* s) { return T::copy(d, s, T::length(s) + 1); }
GAPI static char32_t* g_wcsncpy(char32_t* d, const char32_t* s, size_t n) {
  size_t k = g_wcsnlen(s, n);
  T::copy(d, s, k);
  T::assign(d + k, n - k, 0);
  return d;
}
GAPI static char32_t* g_wcscat(char32_t* d, const char32_t* s) { g_wcscpy(d + T::length(d), s); return d; }
GAPI static char32_t* g_wcschr(const char32_t* s, char32_t c) {
  for (;; s++) {
    if (*s == c) return (char32_t*)s;
    if (!*s) return nullptr;
  }
}
GAPI static char32_t* g_wcsrchr(const char32_t* s, char32_t c) {
  const char32_t* r = nullptr;
  for (;; s++) {
    if (*s == c) r = s;
    if (!*s) return (char32_t*)r;
  }
}
GAPI static char32_t* g_wcsstr(const char32_t* h, const char32_t* n) {
  for (;; h++) {
    size_t i = 0;
    while (n[i] && h[i] == n[i]) i++;
    if (!n[i]) return (char32_t*)h;
    if (!*h) return nullptr;
  }
}
GAPI static size_t g_wcsspn(const char32_t* s, const char32_t* set) { size_t i = 0; while (s[i] && g_wcschr(set, s[i])) i++; return i; }
GAPI static size_t g_wcscspn(const char32_t* s, const char32_t* set) { size_t i = 0; while (s[i] && !g_wcschr(set, s[i])) i++; return i; }
GAPI static char32_t* g_wcspbrk(const char32_t* s, const char32_t* set) { s += g_wcscspn(s, set); return *s ? (char32_t*)s : nullptr; }
GAPI static char32_t* g_wcsdup(const char32_t* s) {
  size_t n = (T::length(s) + 1) * sizeof(char32_t);
  char32_t* d = (char32_t*)lumen_guest_malloc(n);
  return d ? (char32_t*)memcpy(d, s, n) : nullptr;
}
// C.UTF-8 collates by code point
GAPI static int g_wcscoll(const char32_t* a, const char32_t* b) { return g_wcscmp(a, b); }
GAPI static int g_wcscoll_l(const char32_t* a, const char32_t* b, void*) { return g_wcscmp(a, b); }
GAPI static size_t g_wcsxfrm(char32_t* d, const char32_t* s, size_t n) {
  size_t k = T::length(s);
  if (n) { size_t m = k < n ? k : n - 1; T::copy(d, s, m); d[m] = 0; }
  return k;
}
GAPI static size_t g_wcsxfrm_l(char32_t* d, const char32_t* s, size_t n, void*) { return g_wcsxfrm(d, s, n); }
GAPI static char32_t* g_wmemchr(const char32_t* s, char32_t c, size_t n) { return (char32_t*)T::find(s, n, c); }
GAPI static int g_wmemcmp(const char32_t* a, const char32_t* b, size_t n) { return T::compare(a, b, n); }
GAPI static char32_t* g_wmemcpy(char32_t* d, const char32_t* s, size_t n) { return T::copy(d, s, n); }
GAPI static char32_t* g_wmemmove(char32_t* d, const char32_t* s, size_t n) { return T::move(d, s, n); }
GAPI static char32_t* g_wmemset(char32_t* d, char32_t c, size_t n) { return T::assign(d, n, c); }

// guest long is 64-bit, so everything goes through the host's long long parsers
GAPI static int64_t g_wcstol(const char32_t* s, char32_t** e, int b) { return wnum<int64_t>(s, e, [b](const char* p, char** q) { return strtoll(p, q, b); }); }
GAPI static int64_t g_wcstoll(const char32_t* s, char32_t** e, int b) { return g_wcstol(s, e, b); }
GAPI static uint64_t g_wcstoul(const char32_t* s, char32_t** e, int b) { return wnum<uint64_t>(s, e, [b](const char* p, char** q) { return strtoull(p, q, b); }); }
GAPI static uint64_t g_wcstoull(const char32_t* s, char32_t** e, int b) { return g_wcstoul(s, e, b); }
GAPI static float g_wcstof(const char32_t* s, char32_t** e) { return wnum<float>(s, e, [](const char* p, char** q) { return strtof(p, q); }); }
GAPI static double g_wcstod(const char32_t* s, char32_t** e) { return wnum<double>(s, e, [](const char* p, char** q) { return strtod(p, q); }); }
// shortcut: parsed as the host's 80-bit long double then widened to quad, use libquadmath if 113 bits matter
GAPI static __float128 g_wcstold(const char32_t* s, char32_t** e) { return wnum<long double>(s, e, [](const char* p, char** q) { return strtold(p, q); }); }

GAPI static wint g_btowc(int c) { return c >= 0 && c < 0x80 ? c : WEOF_; }
GAPI static int g_wctob(wint c) { return c < 0x80 ? (int)c : -1; }
GAPI static size_t g_mbrtowc(char32_t* pwc, const char* s, size_t n, void* ps) {
  static unsigned char st[8];
  return mbr(pwc, s, n, ps ? (unsigned char*)ps : st);
}
GAPI static size_t g_mbrlen(const char* s, size_t n, void* ps) {
  static unsigned char st[8];
  return mbr(nullptr, s, n, ps ? (unsigned char*)ps : st);
}
GAPI static int g_mbtowc(char32_t* pwc, const char* s, size_t n) {
  if (!s) return 0;  // UTF-8 has no shift state
  unsigned char st[8] = {};
  size_t r = mbr(pwc, s, n, st);
  if (r == (size_t)-2) ilseq(nullptr);
  return r > 4 ? -1 : (int)r;
}
GAPI static int g_mblen(const char* s, size_t n) { return g_mbtowc(nullptr, s, n); }
GAPI static size_t g_wcrtomb(char* s, char32_t wc, void* ps) {
  static unsigned char st0[8];
  unsigned char* st = ps ? (unsigned char*)ps : st0;
  if (!s) { memset(st, 0, 4); return 1; }
  if (st[0]) return ilseq(st);  // an unfinished mbrtowc sequence
  int n = lumen_utf8_encode(wc, s);
  return n ? n : ilseq(st);
}
GAPI static int g_wctomb(char* s, char32_t wc) {
  if (!s) return 0;
  unsigned char st[8] = {};
  return (int)g_wcrtomb(s, wc, st);
}
GAPI static int g_mbsinit(const void* ps) { return !ps || !((const unsigned char*)ps)[0]; }
GAPI static size_t g___ctype_get_mb_cur_max() { return 4; }

GAPI static size_t g_mbsnrtowcs(char32_t* d, const char** src, size_t nms, size_t len, void* ps) {
  static unsigned char st0[8];
  unsigned char* st = ps ? (unsigned char*)ps : st0;
  const char* s = *src;
  size_t o = 0;
  for (; !d || o < len; o++) {
    char32_t c;
    size_t r = mbr(&c, s, nms, st);
    if (r == (size_t)-1) { if (d) *src = s; return r; }
    if (r == (size_t)-2) { s += nms; break; }  // the tail sits in the state now
    if (!r) {
      if (d) { d[o] = 0; *src = nullptr; }
      return o;
    }
    if (d) d[o] = c;
    s += r;
    nms -= r;
  }
  if (d) *src = s;
  return o;
}
GAPI static size_t g_mbsrtowcs(char32_t* d, const char** src, size_t len, void* ps) { return g_mbsnrtowcs(d, src, SIZE_MAX, len, ps); }
GAPI static size_t g_wcsnrtombs(char* d, const char32_t** src, size_t nwc, size_t len, void* ps) {
  static unsigned char st0[8];
  unsigned char* st = ps ? (unsigned char*)ps : st0;
  if (st[0]) return ilseq(st);
  const char32_t* s = *src;
  size_t o = 0;
  for (char b[4]; nwc; s++, nwc--) {
    int n = lumen_utf8_encode(*s, b);
    if (!n) { if (d) *src = s; return ilseq(st); }
    if (d && o + n > len) break;
    if (!*s) {
      if (d) { d[o] = 0; *src = nullptr; }
      return o;
    }
    if (d) memcpy(d + o, b, n);
    o += n;
  }
  if (d) *src = s;
  return o;
}
GAPI static size_t g_wcsrtombs(char* d, const char32_t** src, size_t len, void* ps) { return g_wcsnrtombs(d, src, SIZE_MAX, len, ps); }
GAPI static size_t g_mbstowcs(char32_t* d, const char* s, size_t n) { unsigned char st[8] = {}; return g_mbsnrtowcs(d, &s, SIZE_MAX, n, st); }
GAPI static size_t g_wcstombs(char* d, const char32_t* s, size_t n) { unsigned char st[8] = {}; return g_wcsnrtombs(d, &s, SIZE_MAX, n, st); }

#define CLS(name, k)                                                   \
  GAPI static int g_isw##name(wint c) { return wclass(c, k); }         \
  GAPI static int g_isw##name##_l(wint c, void*) { return wclass(c, k); }
CLS(alnum, ALNUM) CLS(alpha, ALPHA) CLS(blank, BLANK) CLS(cntrl, CNTRL) CLS(digit, DIGIT) CLS(graph, GRAPH)
CLS(lower, LOWER) CLS(print, PRINT) CLS(punct, PUNCT) CLS(space, SPACE) CLS(upper, UPPER) CLS(xdigit, XDIGIT)
GAPI static int g_iswctype(wint c, int64_t k) { return wclass(c, k); }
GAPI static int g_iswctype_l(wint c, int64_t k, void*) { return wclass(c, k); }
GAPI static int64_t g_wctype(const char* n) {
  for (int k = ALNUM; k <= XDIGIT; k++)
    if (!strcmp(n, class_names[k])) return k;
  return 0;
}
GAPI static int64_t g_wctype_l(const char* n, void*) { return g_wctype(n); }
GAPI static wint g_towlower(wint c) { return casemap(c, LCMAP_LOWERCASE); }
GAPI static wint g_towupper(wint c) { return casemap(c, LCMAP_UPPERCASE); }
GAPI static wint g_towlower_l(wint c, void*) { return casemap(c, LCMAP_LOWERCASE); }
GAPI static wint g_towupper_l(wint c, void*) { return casemap(c, LCMAP_UPPERCASE); }

GAPI static int g_wcwidth(char32_t c) {
  // East Asian wide ranges after Markus Kuhn's wcwidth; bionic asks ICU, close enough for a game
  static const char32_t wide[][2] = {{0x1100, 0x115F}, {0x2329, 0x232A}, {0x2E80, 0x303E}, {0x3040, 0xA4CF},
    {0xAC00, 0xD7A3}, {0xF900, 0xFAFF}, {0xFE10, 0xFE19}, {0xFE30, 0xFE6F}, {0xFF00, 0xFF60},
    {0xFFE0, 0xFFE6}, {0x1F300, 0x1F64F}, {0x1F900, 0x1F9FF}, {0x20000, 0x2FFFD}, {0x30000, 0x3FFFD}};
  if (c >= 0x20 && c < 0x7F) return 1;
  if (!c) return 0;
  if (c < 0x20 || (c >= 0x7F && c <= 0xA0) || c > 0x10FFFF) return -1;
  if (c < 0x10000) {
    WORD t = 0;
    wchar_t w = (wchar_t)c;
    if (GetStringTypeW(CT_CTYPE3, &w, 1, &t) && (t & C3_NONSPACING)) return 0;
  }
  for (auto& r : wide)
    if (c >= r[0] && c <= r[1]) return 2;
  return 1;
}

GAPI static wint g_fgetwc(void* gf) {
  FILE* f = lumen_host_file(gf);
  if (!f) return WEOF_;
  unsigned char st[8] = {};
  for (;;) {
    int b = fgetc(f);
    if (b == EOF) {
      if (st[0]) ilseq(st);  // stream ended inside a sequence
      return WEOF_;
    }
    char ch = (char)b;
    char32_t c;
    size_t r = mbr(&c, &ch, 1, st);
    if (r == (size_t)-1) return WEOF_;
    if (r != (size_t)-2) return c;
  }
}
GAPI static wint g_ungetwc(wint c, void* gf) {
  FILE* f = lumen_host_file(gf);
  char b[4];
  int n;
  if (!f || c == WEOF_ || !(n = lumen_utf8_encode(c, b))) return WEOF_;
  // shortcut: needs the CRT to take one pushback per byte, true right after reading them; else ASCII only
  while (n--)
    if (ungetc((unsigned char)b[n], f) == EOF) return WEOF_;
  return c;
}
GAPI static wint g_fputwc(char32_t c, void* gf) {
  FILE* f = lumen_host_file(gf);
  char b[4];
  int n = lumen_utf8_encode(c, b);
  if (!f) return WEOF_;
  if (!n) { ilseq(nullptr); return WEOF_; }
  return fwrite(b, 1, n, f) == (size_t)n ? c : WEOF_;
}

}  // extern "C"

void lumen_wchar_add_symbols(void (*add)(const char* name, void* fn)) {
#define R(n) add(#n, (void*)g_##n);
  R(wcslen) R(wcsnlen) R(wcscmp) R(wcsncmp) R(wcscpy) R(wcsncpy) R(wcscat) R(wcschr) R(wcsrchr)
  R(wcsstr) R(wcsspn) R(wcscspn) R(wcspbrk) R(wcsdup) R(wcscoll) R(wcscoll_l) R(wcsxfrm) R(wcsxfrm_l)
  R(wmemchr) R(wmemcmp) R(wmemcpy) R(wmemmove) R(wmemset)
  R(wcstol) R(wcstoll) R(wcstoul) R(wcstoull) R(wcstof) R(wcstod) R(wcstold)
  R(btowc) R(wctob) R(mbrlen) R(mbrtowc) R(mbtowc) R(wctomb) R(wcrtomb) R(mbstowcs) R(wcstombs)
  R(mbsrtowcs) R(wcsrtombs) R(mbsnrtowcs) R(wcsnrtombs) R(mbsinit) R(mblen) R(__ctype_get_mb_cur_max)
  R(iswalnum) R(iswalpha) R(iswblank) R(iswcntrl) R(iswdigit) R(iswgraph) R(iswlower) R(iswprint)
  R(iswpunct) R(iswspace) R(iswupper) R(iswxdigit)
  R(iswalnum_l) R(iswalpha_l) R(iswblank_l) R(iswcntrl_l) R(iswdigit_l) R(iswgraph_l) R(iswlower_l)
  R(iswprint_l) R(iswpunct_l) R(iswspace_l) R(iswupper_l) R(iswxdigit_l)
  R(iswctype) R(iswctype_l) R(wctype) R(wctype_l) R(towlower) R(towupper) R(towlower_l) R(towupper_l)
  R(wcwidth) R(fgetwc) R(ungetwc) R(fputwc)
#undef R
  add("getwc", (void*)g_fgetwc);
  add("putwc", (void*)g_fputwc);
}
