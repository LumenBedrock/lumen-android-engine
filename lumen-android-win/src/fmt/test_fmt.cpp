// x86_64-w64-mingw32-g++ -std=c++17 -O2 -Wall -static -static-libgcc -static-libstdc++ -o test_fmt.exe test_fmt.cpp guest_fmt.cpp guest_wchar.cpp
// Calls every guest function through SysV function pointers, the way guest code does.
#include "guest_fmt.h"
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <io.h>
#include <map>
#include <string>

#define GAPI __attribute__((sysv_abi))
typedef __builtin_sysv_va_list gva;
typedef uint32_t wint;

static thread_local int g_errno;
extern "C" __attribute__((weak)) int* lumen_guest_errno() { return &g_errno; }
extern "C" __attribute__((weak)) FILE* lumen_host_file(void* f) { return (FILE*)f; }

static std::map<std::string, void*> syms;
template <class F> static F sym(const char* n) {
  auto it = syms.find(n);
  if (it == syms.end()) { printf("FAIL missing symbol %s\n", n); exit(1); }
  return (F)it->second;
}

static int passes, fails;
static void check(const std::string& what, bool ok) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
  ok ? passes++ : fails++;
}
static void checks(const char* what, const std::string& got, const std::string& want) {
  check(std::string(what) + ": \"" + got + "\"" + (got == want ? "" : " want \"" + want + "\""), got == want);
}

typedef int (GAPI *snprintf_t)(char*, size_t, const char*, ...);
typedef int (GAPI *vsnprintf_t)(char*, size_t, const char*, gva);
static snprintf_t g_snprintf;
static vsnprintf_t g_vsnprintf;
#define F(...) ([&] { char b_[512]; g_snprintf(b_, sizeof b_, __VA_ARGS__); return std::string(b_); }())

// a guest-style variadic caller that hands its own va_list to vsnprintf
GAPI static int via_v(char* b, size_t n, const char* f, ...) {
  gva ap;
  __builtin_sysv_va_start(ap, f);
  int r = g_vsnprintf(b, n, f, ap);
  __builtin_sysv_va_end(ap);
  return r;
}

static std::string read_back(FILE* t) {
  char b[64] = {};
  fflush(t);
  rewind(t);
  fgets(b, sizeof b, t);
  return b;
}

int main() {
  lumen_fmt_add_symbols([](const char* n, void* f) { syms[n] = f; });
  g_snprintf = sym<snprintf_t>("snprintf");
  g_vsnprintf = sym<vsnprintf_t>("vsnprintf");

  // --- printf family
  checks("%hhd %hhu", F("%hhd %hhu", 300, 257), "44 1");
  checks("%hd %hu", F("%hd %hu", 70000, 65537), "4464 1");
  checks("%d %i %u", F("%d %i %u", INT_MIN, -1, 4000000000u), "-2147483648 -1 4000000000");
  checks("%ld INT64_MIN", F("%ld", INT64_MIN), "-9223372036854775808");
  checks("%lld %llu", F("%lld %llu", INT64_MAX, UINT64_MAX), "9223372036854775807 18446744073709551615");
  checks("%lx %lX %#lo", F("%lx %lX %#lo", 0xffffffffffffffffULL, 0xabcdef0123ULL, 8ULL), "ffffffffffffffff ABCDEF0123 010");
  checks("%zu %zd %jd %td %qd", F("%zu %zd %jd %td %qd", SIZE_MAX, (int64_t)-5, INTMAX_MIN, (int64_t)-6, (int64_t)1 << 40),
         "18446744073709551615 -5 -9223372036854775808 -6 1099511627776");
  checks("%5.2f", F("[%5.2f]", 3.14159), "[ 3.14]");
  checks("%-8s|", F("%-8s|", "ab"), "ab      |");
  checks("%*d %-*d", F("[%*d][%-*d]", 5, 42, 4, 7), "[   42][7   ]");
  checks("%*d negative width", F("[%*d]", -4, 7), "[7   ]");
  checks("%.*s", F("%.*s|%.*s", 3, "abcdef", -1, "xy"), "abc|xy");
  checks("%p", F("%p %p", (void*)0x1234abcd, (void*)nullptr), "0x1234abcd 0x0");
  checks("%10p %-6p|", F("[%10p][%-6p|", (void*)0xff, (void*)0x1), "[      0xff][0x1   |");
  checks("%c", F("%c%c%3c", 'A', 'z', '!'), "Az  !");
  checks("%ls %lc %S non-BMP", F("%ls|%lc|%S", U"a\U0001F600b", (wint)0x1F600, U"é"),
         "a\xF0\x9F\x98\x80" "b|\xF0\x9F\x98\x80|\xC3\xA9");
  checks("%.5ls keeps chars whole", F("[%.5ls][%6ls]", U"ab\U0001F600", U"é"), "[ab][    \xC3\xA9]");
  checks("%Lf", F("%Lf %.2Lf", (__float128)2.5, (__float128)-1.126), "2.500000 -1.13");
  checks("%Lf mixed with int/double", F("%Lf %d %.1f %Lg", (__float128)0.25, 5, 1.5, (__float128)1e30), "0.250000 5 1.5 1e+30");
  checks("%Lf from overflow area", F("%.0f%.0f%.0f%.0f%.0f%.0f%.0f%.0f %Lf %d", 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, (__float128)9.5, 10),
         "12345678 9.500000 10");
  checks("%e %g %G", F("%e %g %g %G", 12345.678, 0.0001, 1e20, 1e-10), "1.234568e+04 0.0001 1e+20 1E-10");
  checks("%a", F("%a %a", 1.5, -0.1), "0x1.8p+0 -0x1.999999999999ap-4");
  check("%a round-trips", strtod(F("%a", 0.1).c_str(), nullptr) == 0.1);
  checks("%% and unknown conversion", F("100%% %y"), "100% %y");
  checks("positional printed literally (shortcut)", F("%1$s", "x"), "%1$s");
  {
    char b[5];
    int r = g_snprintf(b, sizeof b, "%s", "hello world");
    check("snprintf truncation returns 11, buf \"hell\"", r == 11 && !strcmp(b, "hell"));
    check("snprintf(NULL, 0) returns length", g_snprintf(nullptr, 0, "%d", 12345) == 5);
  }
  {
    int n = 0;
    int64_t ln = -1;
    signed char hn = 0;
    F("abc%n de%ln%hhn", &n, &ln, &hn);
    check("%n %ln %hhn", n == 3 && ln == 6 && hn == 6);
  }
  g_errno = 2;
  checks("%m", F("%m"), "No such file or directory");
  g_errno = 999;
  checks("%m unknown", F("%m"), "Unknown error 999");
  {
    char b[64];
    int r = via_v(b, sizeof b, "%s %ld %f %ls", "v", INT64_MIN, 0.5, U"\U0001F600");
    check("vsnprintf with a guest va_list", r == 36 && !strcmp(b, "v -9223372036854775808 0.500000 \xF0\x9F\x98\x80"));
    r = sym<int (GAPI *)(char*, const char*, ...)>("sprintf")(b, "%s-%03d", "id", 7);
    check("sprintf", r == 6 && !strcmp(b, "id-007"));
    r = sym<int (GAPI *)(char*, size_t, int, size_t, const char*, ...)>("__snprintf_chk")(b, 8, 0, sizeof b, "%d", 123456789);
    check("__snprintf_chk", r == 9 && !strcmp(b, "1234567"));
    r = sym<int (GAPI *)(char*, int, size_t, const char*, ...)>("__sprintf_chk")(b, 0, sizeof b, "<%x>", 255);
    check("__sprintf_chk", r == 4 && !strcmp(b, "<ff>"));
  }
  {
    char* p = nullptr;
    int r = sym<int (GAPI *)(char**, const char*, ...)>("asprintf")(&p, "x=%d %s", 42, "ok");
    check("asprintf", r == 7 && p && !strcmp(p, "x=42 ok"));
    free(p);
  }
  {
    FILE* t = tmpfile();
    int r = sym<int (GAPI *)(void*, const char*, ...)>("fprintf")(t, "a%db%ls", 7, U"é");
    checks("fprintf", read_back(t), "a7b\xC3\xA9");
    check("fprintf returns bytes", r == 5);
    fclose(t);
    t = tmpfile();
    r = sym<int (GAPI *)(int, const char*, ...)>("dprintf")(_fileno(t), "z%d", 9);
    checks("dprintf", read_back(t), "z9");
    fclose(t);
    fflush(stdout);
    r = sym<int (GAPI *)(const char*, ...)>("printf")("%s\n", "PASS guest printf writes to stdout");
    fflush(stdout);
    r == 35 ? passes++ : (fails++, printf("FAIL guest printf returned %d\n", r));
  }

  // --- scanf family
  typedef int (GAPI *sscanf_t)(const char*, const char*, ...);
  sscanf_t g_sscanf = sym<sscanf_t>("sscanf");
  {
    int d = 0, n = 0;
    int64_t ld = -1;
    double lf = 0;
    char s[16] = {}, c = 0;
    int r = g_sscanf("-7 9000000000 2.5 word Z rest", "%d %ld %lf %s %c %n", &d, &ld, &lf, s, &c, &n);
    check("sscanf %d %ld %lf %s %c %n", r == 5 && d == -7 && ld == 9000000000LL && lf == 2.5 && !strcmp(s, "word") && c == 'Z' && n == 25);
    char w[16] = {};
    r = g_sscanf("abcDEF", "%[a-z]", w);
    check("sscanf %[a-z]", r == 1 && !strcmp(w, "abc"));
    size_t z = 0;
    signed char hh = 0;
    r = g_sscanf("123 77 -3", "%zu %*d %hhd", &z, &hh);
    check("sscanf %zu %*d %hhd", r == 2 && z == 123 && hh == -3);
    __float128 q = 0, q2 = 7;
    r = g_sscanf("6.25", "%Lf %Lf", &q, &q2);
    check("sscanf %Lf into quad, unassigned one untouched", r == 1 && q == 6.25 && q2 == 7);
    char32_t wc = 0;
    r = g_sscanf("ab", "%c%lc", &c, &wc);
    check("sscanf %lc unsupported: stops there, logs", r == 1 && c == 'a');
    FILE* t = tmpfile();
    fputs("12 abc", t);
    rewind(t);
    r = sym<int (GAPI *)(void*, const char*, ...)>("fscanf")(t, "%ld %3s", &ld, s);
    check("fscanf", r == 2 && ld == 12 && !strcmp(s, "abc"));
    fclose(t);
  }

  // --- wide printf
  {
    typedef int (GAPI *swprintf_t)(char32_t*, size_t, const char32_t*, ...);
    swprintf_t g_swprintf = sym<swprintf_t>("swprintf");
    char32_t wb[32];
    int r = g_swprintf(wb, 32, U"%ls=%d %s é", U"\U0001F600", 7, "ok");
    check("swprintf %ls %d %s", r == 8 && std::u32string(wb) == U"\U0001F600=7 ok é");
    r = g_swprintf(wb, 3, U"%d", 12345);
    check("swprintf overflow -> -1 EOVERFLOW", r == -1 && g_errno == 75 && std::u32string(wb) == U"12");
  }

  // --- multibyte
  typedef size_t (GAPI *mbrtowc_t)(char32_t*, const char*, size_t, void*);
  mbrtowc_t g_mbrtowc = sym<mbrtowc_t>("mbrtowc");
  auto g_mbsinit = sym<int (GAPI *)(const void*)>("mbsinit");
  {
    uint64_t st = 0;
    char32_t wc = 0;
    check("mbrtowc partial -> -2", g_mbrtowc(&wc, "\xF0\x9F", 2, &st) == (size_t)-2 && !g_mbsinit(&st));
    check("mbrtowc completes U+1F600 -> 2", g_mbrtowc(&wc, "\x98\x80", 2, &st) == 2 && wc == 0x1F600 && g_mbsinit(&st));
    check("mbrtowc byte by byte", g_mbrtowc(&wc, "\xC3", 1, &st) == (size_t)-2 && g_mbrtowc(&wc, "\xA9", 1, &st) == 1 && wc == 0xE9);
    g_errno = 0;
    check("mbrtowc overlong -> -1 EILSEQ", g_mbrtowc(&wc, "\xC0\x80", 2, &st) == (size_t)-1 && g_errno == 84 && g_mbsinit(&st));
    check("mbrtowc surrogate -> -1", g_mbrtowc(&wc, "\xED\xA0\x80", 3, &st) == (size_t)-1);
    check("mbrtowc bad continuation -> -1", g_mbrtowc(&wc, "\xE2\x28\xA1", 3, &st) == (size_t)-1);
    check("mbrtowc ASCII and NUL", g_mbrtowc(&wc, "A", 1, &st) == 1 && wc == 'A' && g_mbrtowc(&wc, "", 1, &st) == 0);
    check("mbrtowc n=0 -> -2", g_mbrtowc(&wc, "A", 0, &st) == (size_t)-2);
    char b[8];
    auto g_wcrtomb = sym<size_t (GAPI *)(char*, char32_t, void*)>("wcrtomb");
    check("wcrtomb U+1F600", g_wcrtomb(b, 0x1F600, &st) == 4 && !memcmp(b, "\xF0\x9F\x98\x80", 4));
    check("wcrtomb surrogate -> -1", g_wcrtomb(b, 0xD800, &st) == (size_t)-1 && g_errno == 84);
    check("mbtowc/mblen", sym<int (GAPI *)(char32_t*, const char*, size_t)>("mbtowc")(&wc, "\xC3\xA9", 2) == 2 && wc == 0xE9 &&
                              sym<int (GAPI *)(const char*, size_t)>("mblen")("\xC3", 1) == -1);
    const char* p = "h\xC3\xA9\xF0\x9F\x98\x80";
    char32_t w[8];
    size_t r = sym<size_t (GAPI *)(char32_t*, const char**, size_t, void*)>("mbsrtowcs")(w, &p, 8, &st);
    check("mbsrtowcs", r == 3 && !p && std::u32string(w) == U"hé\U0001F600");
    const char32_t* wp = U"hé\U0001F600";
    char nb[16];
    auto g_wcsrtombs = sym<size_t (GAPI *)(char*, const char32_t**, size_t, void*)>("wcsrtombs");
    r = g_wcsrtombs(nb, &wp, sizeof nb, &st);
    check("wcsrtombs", r == 7 && !wp && !strcmp(nb, "h\xC3\xA9\xF0\x9F\x98\x80"));
    wp = U"hé\U0001F600";
    r = g_wcsrtombs(nb, &wp, 5, &st);
    check("wcsrtombs stops before a char that does not fit", r == 3 && wp && *wp == 0x1F600);
    check("wcstombs(NULL) counts bytes", sym<size_t (GAPI *)(char*, const char32_t*, size_t)>("wcstombs")(nullptr, U"é\U0001F600", 0) == 6);
    check("__ctype_get_mb_cur_max", sym<size_t (GAPI *)()>("__ctype_get_mb_cur_max")() == 4);
  }

  // --- wide strings and numbers
  {
    typedef int64_t (GAPI *wcstol_t)(const char32_t*, char32_t**, int);
    wcstol_t g_wcstol = sym<wcstol_t>("wcstol");
    const char32_t* s = U"  -123abc";
    char32_t* e = nullptr;
    check("wcstol value and endptr", g_wcstol(s, &e, 10) == -123 && e == s + 6);
    check("wcstol is 64-bit", g_wcstol(U"0xffffffffff", nullptr, 16) == 0xffffffffffLL);
    g_errno = 0;
    check("wcstol overflow -> ERANGE", g_wcstol(U"99999999999999999999", nullptr, 10) == INT64_MAX && g_errno == 34);
    check("wcstol stops at non-ASCII", g_wcstol(U"42٣", &e, 10) == 42 && *e == 0x663);
    check("wcstoul max", sym<uint64_t (GAPI *)(const char32_t*, char32_t**, int)>("wcstoul")(U"18446744073709551615", nullptr, 10) == UINT64_MAX);
    s = U"2.5e3x";
    check("wcstod endptr", sym<double (GAPI *)(const char32_t*, char32_t**)>("wcstod")(s, &e) == 2500.0 && e == s + 5);
    check("wcstof", sym<float (GAPI *)(const char32_t*, char32_t**)>("wcstof")(U"0.75", nullptr) == 0.75f);
    check("wcstold returns quad", sym<__float128 (GAPI *)(const char32_t*, char32_t**)>("wcstold")(U"-0.5", nullptr) == -0.5);
    typedef int (GAPI *wcscmp_t)(const char32_t*, const char32_t*);
    wcscmp_t g_wcscmp = sym<wcscmp_t>("wcscmp");
    check("wcscmp ordering", g_wcscmp(U"abc", U"abd") < 0 && g_wcscmp(U"abd", U"abc") > 0 && g_wcscmp(U"abc", U"abc") == 0 &&
                                 g_wcscmp(U"ab", U"abc") < 0 && g_wcscmp(U"\U0001F600", U"z") > 0);
    check("wcsncmp", sym<int (GAPI *)(const char32_t*, const char32_t*, size_t)>("wcsncmp")(U"abcX", U"abcY", 3) == 0);
    check("wcslen", sym<size_t (GAPI *)(const char32_t*)>("wcslen")(U"a\U0001F600") == 2);
    const char32_t* h = U"hello world";
    check("wcsstr", sym<char32_t* (GAPI *)(const char32_t*, const char32_t*)>("wcsstr")(h, U"o w") == h + 4);
    check("wcsrchr", sym<char32_t* (GAPI *)(const char32_t*, char32_t)>("wcsrchr")(h, U'o') == h + 7);
    check("wcscspn/wcsspn", sym<size_t (GAPI *)(const char32_t*, const char32_t*)>("wcscspn")(h, U" ") == 5 &&
                                sym<size_t (GAPI *)(const char32_t*, const char32_t*)>("wcsspn")(h, U"hel") == 4);
    char32_t* d = sym<char32_t* (GAPI *)(const char32_t*)>("wcsdup")(U"x\U0001F600");
    check("wcsdup", std::u32string(d) == U"x\U0001F600");
    free(d);
    char32_t buf[8];
    sym<char32_t* (GAPI *)(char32_t*, char32_t, size_t)>("wmemset")(buf, U'q', 3);
    buf[3] = 0;
    check("wmemset", std::u32string(buf) == U"qqq");
  }

  // --- classification
  {
    typedef int (GAPI *isw_t)(wint);
    typedef wint (GAPI *tow_t)(wint);
    check("iswalpha", sym<isw_t>("iswalpha")('a') && sym<isw_t>("iswalpha")(0xE9) && sym<isw_t>("iswalpha")(0x4E00) && !sym<isw_t>("iswalpha")('1'));
    check("iswupper/iswlower", sym<isw_t>("iswupper")(0xC9) && sym<isw_t>("iswlower")(0xE9) && !sym<isw_t>("iswupper")(0xE9));
    check("iswdigit ASCII only", sym<isw_t>("iswdigit")('7') && !sym<isw_t>("iswdigit")(0x663));
    check("iswspace", sym<isw_t>("iswspace")(' ') && sym<isw_t>("iswspace")(0x3000) && !sym<isw_t>("iswspace")('x'));
    check("iswpunct/iswprint", sym<isw_t>("iswpunct")('!') && sym<isw_t>("iswprint")(' ') && !sym<isw_t>("iswprint")('\n'));
    check("towupper/towlower", sym<tow_t>("towupper")(0xE9) == 0xC9 && sym<tow_t>("towlower")('A') == 'a' &&
                                   sym<tow_t>("towlower")(0x410) == 0x430 && sym<tow_t>("towupper")(0x1F600) == 0x1F600);
    auto g_wctype = sym<int64_t (GAPI *)(const char*)>("wctype");
    auto g_iswctype = sym<int (GAPI *)(wint, int64_t)>("iswctype");
    check("wctype/iswctype", g_iswctype('a', g_wctype("alpha")) && !g_iswctype('a', g_wctype("digit")) && g_wctype("nope") == 0);
    auto g_wcwidth = sym<int (GAPI *)(char32_t)>("wcwidth");
    check("wcwidth", g_wcwidth('a') == 1 && g_wcwidth(0x4E00) == 2 && g_wcwidth(0x1F600) == 2 && g_wcwidth(0x301) == 0 && g_wcwidth(1) == -1);
  }

  // --- wide stdio
  {
    FILE* t = tmpfile();
    auto g_fputwc = sym<wint (GAPI *)(char32_t, void*)>("fputwc");
    auto g_fgetwc = sym<wint (GAPI *)(void*)>("fgetwc");
    check("fputwc", g_fputwc(0x1F600, t) == 0x1F600 && sym<wint (GAPI *)(char32_t, void*)>("putwc")('x', t) == 'x');
    rewind(t);
    wint a = g_fgetwc(t);
    check("fgetwc decodes U+1F600", a == 0x1F600);
    check("ungetwc multi-byte", sym<wint (GAPI *)(wint, void*)>("ungetwc")(a, t) == a && g_fgetwc(t) == 0x1F600);
    check("getwc then WEOF", sym<wint (GAPI *)(void*)>("getwc")(t) == 'x' && g_fgetwc(t) == 0xFFFFFFFF);
    fclose(t);
  }

  printf("%d passed, %d failed\n", passes, fails);
  return fails != 0;
}
