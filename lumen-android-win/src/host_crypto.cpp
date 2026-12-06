// p256_* and sha256 of lumen_host_api.h for the game's XAL (com.microsoft.xal.crypto.Ecdsa / ShaHasher): the OpenSSL that
// libcurl already needs (libcrypto-3-x64.dll). Loaded by name, so no OpenSSL headers or import library are needed here.
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "common.h"
#include "../include/lumen_host_api.h"

namespace {
typedef void* (*P)();
struct Crypto {
    bool ok = false;
    void* (*EC_GROUP_new_by_curve_name)(int);
    void (*EC_GROUP_free)(void*);
    int (*EC_GROUP_order_bits)(const void*);
    void* (*EC_KEY_new)();
    void (*EC_KEY_free)(void*);
    int (*EC_KEY_set_group)(void*, const void*);
    int (*EC_KEY_generate_key)(void*);
    const void* (*EC_KEY_get0_public_key)(const void*);
    int (*EC_POINT_get_affine_coordinates)(const void*, const void*, void*, void*, void*);
    void* (*ECDSA_do_sign)(const unsigned char*, int, void*);
    void (*ECDSA_SIG_free)(void*);
    const void* (*ECDSA_SIG_get0_r)(const void*);
    const void* (*ECDSA_SIG_get0_s)(const void*);
    void* (*BN_new)();
    void (*BN_free)(void*);
    int (*BN_bn2binpad)(const void*, unsigned char*, int);
    unsigned char* (*SHA256)(const unsigned char*, size_t, unsigned char*);
};
Crypto C;

void load() {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, [](PINIT_ONCE, PVOID, PVOID*) -> BOOL {
        HMODULE m = LoadLibraryA("libcrypto-3-x64.dll");
        if (!m) { lumen_log("crypto: libcrypto-3-x64.dll not found"); return TRUE; }
        bool all = true;
#define F(n) C.n = (decltype(C.n))GetProcAddress(m, #n); if (!C.n) { all = false; lumen_log("crypto: missing " #n); }
        F(EC_GROUP_new_by_curve_name) F(EC_GROUP_free) F(EC_GROUP_order_bits) F(EC_KEY_new) F(EC_KEY_free) F(EC_KEY_set_group)
        F(EC_KEY_generate_key) F(EC_KEY_get0_public_key) F(EC_POINT_get_affine_coordinates) F(ECDSA_do_sign) F(ECDSA_SIG_free)
        F(ECDSA_SIG_get0_r) F(ECDSA_SIG_get0_s) F(BN_new) F(BN_free) F(BN_bn2binpad) F(SHA256)
#undef F
        C.ok = all;
        return TRUE;
    }, nullptr, nullptr);
}

struct Key { void* ec; void* group; };
}

GAPI void* host_p256_generate(uint8_t x[32], uint8_t y[32]) {
    load();
    if (!C.ok) return nullptr;
    Key* k = new Key{nullptr, C.EC_GROUP_new_by_curve_name(415 /* NID_X9_62_prime256v1 */)};
    k->ec = C.EC_KEY_new();
    void *bx = C.BN_new(), *by = C.BN_new();
    bool ok = k->group && k->ec && bx && by && C.EC_KEY_set_group(k->ec, k->group) == 1 && C.EC_KEY_generate_key(k->ec) == 1;
    const void* pub = ok ? C.EC_KEY_get0_public_key(k->ec) : nullptr;
    ok = pub && C.EC_POINT_get_affine_coordinates(k->group, pub, bx, by, nullptr) == 1 &&
         C.BN_bn2binpad(bx, x, 32) == 32 && C.BN_bn2binpad(by, y, 32) == 32;
    if (bx) C.BN_free(bx);
    if (by) C.BN_free(by);
    if (!ok) { lumen_log("crypto: p256 generate failed"); if (k->ec) C.EC_KEY_free(k->ec); if (k->group) C.EC_GROUP_free(k->group); delete k; return nullptr; }
    return k;
}

// signs `digest` as it is (no hashing), returns r || s, 32 bytes each; 0 on success
GAPI int host_p256_sign(void* key, const void* digest, size_t n, uint8_t sig[64]) {
    if (!key || !C.ok) return -1;
    Key* k = (Key*)key;
    void* s = C.ECDSA_do_sign((const unsigned char*)digest, (int)n, k->ec);
    if (!s) return -1;
    int r = C.BN_bn2binpad(C.ECDSA_SIG_get0_r(s), sig, 32) == 32 && C.BN_bn2binpad(C.ECDSA_SIG_get0_s(s), sig + 32, 32) == 32 ? 0 : -1;
    C.ECDSA_SIG_free(s);
    return r;
}

GAPI void host_p256_free(void* key) {
    if (!key) return;
    Key* k = (Key*)key;
    C.EC_KEY_free(k->ec);
    C.EC_GROUP_free(k->group);
    delete k;
}

GAPI void host_sha256(const void* data, size_t n, uint8_t out[32]) {
    load();
    if (C.ok) C.SHA256((const unsigned char*)data, n, out); else memset(out, 0, 32);
}
