// Test only (env LUMEN_HTTP_SHAPE=1): logs the shape of each libcurl request, so the Windows host and the Linux engine
// (trace build, lib_http_client.cpp under LUMEN_JNI_TRACE) can be diffed. Never logs a body, a query string or a
// secret-looking header value: those appear only as length + the first 8 hex digits of their sha256.
// Lines: version, TLS ClientHello summary (JA3 fields), ALPN/TLS result, request line + headers, body length + sha256.
#pragma once
#include <curl/curl.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace http_shape {

inline std::string sha256_hex(const void* data, size_t len) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
        0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
        0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::string m((const char*) data, len);
    m += '\x80';
    while (m.size() % 64 != 56) m += '\0';
    for (int i = 7; i >= 0; i--) m += (char) (((uint64_t) len * 8) >> (i * 8));
    auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[64], v[8];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t) (uint8_t) m[off + 4 * i] << 24 | (uint32_t) (uint8_t) m[off + 4 * i + 1] << 16 |
                   (uint32_t) (uint8_t) m[off + 4 * i + 2] << 8 | (uint8_t) m[off + 4 * i + 3];
        for (int i = 16; i < 64; i++)
            w[i] = w[i - 16] + (rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
                   (rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10));
        memcpy(v, h, sizeof v);
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = v[7] + (rotr(v[4], 6) ^ rotr(v[4], 11) ^ rotr(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
            uint32_t t2 = (rotr(v[0], 2) ^ rotr(v[0], 13) ^ rotr(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            memmove(v + 1, v, 7 * sizeof(uint32_t));
            v[4] += t1;
            v[0] = t1 + t2;
        }
        for (int i = 0; i < 8; i++) h[i] += v[i];
    }
    char out[65];
    for (int i = 0; i < 8; i++) snprintf(out + 8 * i, 9, "%08x", h[i]);
    return out;
}

// "len=N sha=xxxxxxxx": lets two captures be compared without showing the value
inline std::string fingerprint(const char* s, size_t n) {
    return "<len=" + std::to_string(n) + " sha=" + sha256_hex(s, n).substr(0, 8) + ">";
}

inline bool secret_name(std::string n) {
    for (auto& c : n) c = (char) tolower((unsigned char) c);
    for (const char* w : {"auth", "token", "cookie", "key", "sig", "session", "secret", "pass", "email", "account", "id"})
        if (n.find(w) != std::string::npos) return true;
    return false;
}

typedef void (*LogFn)(const char* line);

// one request line or header line as sent: query string and secret-looking values replaced by their fingerprint
inline void log_header_line(LogFn log, const char* p, size_t n, bool request_line) {
    std::string l(p, n);
    const char* colon = (const char*) memchr(p, ':', n);
    size_t q = l.find('?');
    if (request_line) {   // keep method, path and version, fingerprint the query
        size_t sp = q == std::string::npos ? q : l.find(' ', q);
        if (sp == std::string::npos) sp = l.size();
        if (q != std::string::npos) l = l.substr(0, q) + "?" + fingerprint(p + q + 1, sp - q - 1) + l.substr(sp);
    } else if (colon && colon != p) {
        size_t v = colon - p + 1;
        while (v < n && p[v] == ' ') v++;
        std::string name(p, colon - p);
        bool long_opaque = n - v > 40 && strspn(l.c_str() + v, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=_-.") >= n - v;
        if (secret_name(name) || long_opaque) l = std::string(p, v) + fingerprint(p + v, n - v);
    }
    log(("> " + l).c_str());
}

inline void log_header_block(LogFn log, const char* p, size_t n) {
    for (size_t pos = 0; pos < n;) {
        size_t end = pos;
        while (end < n && p[end] != '\r' && p[end] != '\n') end++;
        if (end > pos) log_header_line(log, p + pos, end - pos, pos == 0);
        pos = end + 1;
    }
}

// body: length + sha256; for a form body also each key with its value's fingerprint (shows which field differs)
inline void log_body(LogFn log, const std::string& b) {
    std::string s = "body " + std::to_string(b.size()) + " bytes sha256=" + sha256_hex(b.data(), b.size());
    if (b.find('=') != std::string::npos && strspn(b.c_str(), "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789%._~+=&*-") == b.size()) {
        s += " form:";
        for (size_t pos = 0; pos <= b.size();) {
            size_t amp = b.find('&', pos);
            if (amp == std::string::npos) amp = b.size();
            size_t eq = b.find('=', pos);
            if (eq == std::string::npos || eq > amp) eq = amp;
            s += " " + (eq < amp ? b.substr(pos, eq - pos) + "=" + fingerprint(b.data() + eq + 1, amp - eq - 1) : fingerprint(b.data() + pos, amp - pos));
            pos = amp + 1;
        }
    }
    log(s.c_str());
}

// JA3 fields (version,ciphers,extensions,groups,point formats) plus ALPN, versions, signature algorithms, key shares, SNI
inline void log_client_hello(LogFn log, const uint8_t* p, size_t n) {
    auto u16 = [&](size_t o) { return o + 2 <= n ? (unsigned) (p[o] << 8 | p[o + 1]) : 0u; };
    auto list16 = [&](size_t o, size_t len) {
        std::string s;
        for (size_t i = 0; i + 1 < len && o + i + 2 <= n; i += 2) s += (s.empty() ? "" : "-") + std::to_string(u16(o + i));
        return s;
    };
    size_t o = 4 + 2 + 32;                               // type+len, legacy_version, random
    if (n < o + 1) return;
    o += 1 + p[o];                                       // session id
    size_t cl = u16(o);
    std::string ciphers = list16(o + 2, cl);
    o += 2 + cl;
    if (o >= n) return;
    o += 1 + p[o];                                       // compression methods
    size_t end = o + 2 + u16(o);
    std::string exts, groups, formats, alpn, versions, sigalgs, shares, sni;
    for (o += 2; o + 4 <= end && o + 4 <= n; o += 4 + u16(o + 2)) {
        unsigned type = u16(o), len = u16(o + 2);
        size_t d = o + 4;
        if (d + len > n) break;
        exts += (exts.empty() ? "" : "-") + std::to_string(type);
        if (type == 10) groups = list16(d + 2, u16(d));
        else if (type == 11) for (size_t i = 0; i < p[d] && d + 1 + i < n; i++) formats += (i ? "-" : "") + std::to_string(p[d + 1 + i]);
        else if (type == 13) sigalgs = list16(d + 2, u16(d));
        else if (type == 43) versions = list16(d + 1, p[d]);
        else if (type == 16) for (size_t i = d + 2; i < d + len; i += 1 + p[i]) alpn += (alpn.empty() ? "" : ",") + std::string((const char*) p + i + 1, p[i]);
        else if (type == 51) for (size_t i = d + 2; i + 4 <= d + len; i += 4 + u16(i + 2)) shares += (shares.empty() ? "" : "-") + std::to_string(u16(i));
        else if (type == 0 && len > 5) sni.assign((const char*) p + d + 5, u16(d + 3));
    }
    std::string ja3 = std::to_string(u16(4)) + "," + ciphers + "," + exts + "," + groups + "," + formats;
    log(("tls hello: ja3=" + ja3 + " ja3sha=" + sha256_hex(ja3.data(), ja3.size()).substr(0, 8) + " alpn=" + alpn +
         " versions=" + versions + " sigalgs=" + sigalgs + " keyshares=" + shares + " sni=" + sni).c_str());
}

// attach to a handle before curl_easy_perform, call finish() after it
struct Trace {
    LogFn log = nullptr;
    std::string body;
    bool hello = false;

    Trace(CURL* c, LogFn fn) {
        if (!getenv("LUMEN_HTTP_SHAPE")) return;
        log = fn;
        log((std::string("curl ") + curl_version()).c_str());
        curl_easy_setopt(c, CURLOPT_DEBUGFUNCTION, &Trace::debug);
        curl_easy_setopt(c, CURLOPT_DEBUGDATA, this);
        curl_easy_setopt(c, CURLOPT_VERBOSE, 1L);
    }
    void finish(CURL* c) {
        if (!log) return;
        log_body(log, body);
        curl_easy_setopt(c, CURLOPT_VERBOSE, 0L);
        log = nullptr;
    }
    static int debug(CURL*, curl_infotype type, char* data, size_t size, void* user) {
        auto t = (Trace*) user;
        if (!t->log) return 0;
        if (type == CURLINFO_HEADER_OUT) {
            log_header_block(t->log, data, size);
        } else if (type == CURLINFO_HEADER_IN && size > 5 && !strncmp(data, "HTTP/", 5)) {
            std::string l(data, size);
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            t->log(("< " + l).c_str());
        } else if (type == CURLINFO_DATA_OUT) {
            t->body.append(data, size);
        } else if (type == CURLINFO_SSL_DATA_OUT && !t->hello && size > 4 && (uint8_t) data[0] == 1) { // handshake msg 1 = ClientHello
            t->hello = true;
            log_client_hello(t->log, (const uint8_t*) data, size);
        } else if (type == CURLINFO_TEXT) {
            for (const char* w : {"ALPN", "SSL connection using", "using HTTP", "Connected to", "upload completely sent", "Done waiting for 100"})
                if (!strncmp(data, w, strlen(w))) {
                    std::string l(data, size);
                    while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
                    t->log(("* " + l).c_str());
                    break;
                }
        }
        return 0;
    }
};

}
