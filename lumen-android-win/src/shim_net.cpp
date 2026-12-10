// Sockets, name lookup and fd readiness (poll/select/epoll) for the guest, on Winsock 2.
// Guest-visible values are Linux/bionic: AF_INET6 = 10, SOL_SOCKET = 1, Linux option numbers, errno, struct layouts.
// A guest socket fd is a CRT fd on NUL (so fd numbers come from the one CRT table) plus an fd -> SOCKET entry here;
// _close() then never touches the socket, closesocket() does.
#define FD_SETSIZE 1024   // Winsock's fd_set is a SOCKET list; room for every guest socket
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <iphlpapi.h>
#include "common.h"
#include <io.h>
#include <fcntl.h>
#include <algorithm>
#include <climits>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

static int fail(int linux_e) { *lumen_guest_errno() = linux_e; return -1; }
// WSAE* = 10000 + BSD errno; below 35 BSD and Linux agree, above they differ
static int wsa_errno(int w) {
    static const int from35[] = {11, 115, 114, 88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 98, 99, 100,
                                 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 40, 36, 112, 113};
    if (w >= 10035 && w <= 10065) return from35[w - 10035];
    if (w > 10000 && w < 10035) return w - 10000;
    return 5; // EIO
}
static int fail_wsa() { return fail(wsa_errno(WSAGetLastError())); }
#define LOG_ONCE(...) do { static int n_; if (n_++ < 3) lumen_log(__VA_ARGS__); } while (0)

// ---------------- fd table ----------------
struct Sock { SOCKET s; bool nonblock; };
#pragma pack(push, 1)
struct g_epoll_event { uint32_t events; uint64_t data; };   // packed on x86_64 Linux
#pragma pack(pop)
static_assert(sizeof(g_epoll_event) == 12, "bionic x86_64 epoll_event");
static std::map<int, Sock> g_socks;
static std::map<int, std::map<int, g_epoll_event>> g_epolls;   // epoll fd -> interest list
static std::mutex g_mx;                                          // guards both maps

static bool g_trace;                                             // LUMEN_NET_TRACE
static SOCKET sock_of(int fd, bool* nonblock = nullptr) {
    std::lock_guard<std::mutex> l(g_mx);
    auto it = g_socks.find(fd);
    if (it == g_socks.end()) return INVALID_SOCKET;
    if (nonblock) *nonblock = it->second.nonblock;
    return it->second.s;
}
static int not_sock(int fd) { return fail(_get_osfhandle(fd) == -1 ? 9 : 88); } // EBADF / ENOTSOCK
#define SOCK(fd) SOCKET s = sock_of(fd); if (s == INVALID_SOCKET) return not_sock(fd)

static int set_nonblock(SOCKET s, int fd, bool on) {
    u_long v = on;
    if (ioctlsocket(s, FIONBIO, &v)) return fail_wsa();
    std::lock_guard<std::mutex> l(g_mx);
    auto it = g_socks.find(fd);
    if (it != g_socks.end()) it->second.nonblock = on;
    return 0;
}
static int new_fd(SOCKET s, bool nonblock) {
    int fd = _wopen(L"NUL", _O_RDWR | _O_BINARY | _O_NOINHERIT);
    if (fd < 0) { closesocket(s); return fail(24); }
    u_long v = nonblock; // also undoes Windows' inheritance of non-blocking mode by accept()ed sockets
    ioctlsocket(s, FIONBIO, &v);
    std::lock_guard<std::mutex> l(g_mx);
    g_socks[fd] = {s, nonblock};
    return fd;
}

bool net_is_socket(int fd) { return sock_of(fd) != INVALID_SOCKET; }
void net_close(int fd) {
    SOCKET s = INVALID_SOCKET;
    {
        std::lock_guard<std::mutex> l(g_mx);
        for (auto& e : g_epolls) e.second.erase(fd); // Linux drops closed fds from epoll sets
        g_epolls.erase(fd);
        auto it = g_socks.find(fd);
        if (it == g_socks.end()) return;
        s = it->second.s;
        g_socks.erase(it);
        if (g_trace) lumen_log("net close(%d)", fd);
        for (auto& o : g_socks) if (o.second.s == s) return; // a dup still uses it
    }
    closesocket(s);
}
void net_dup(int from, int to) {
    std::lock_guard<std::mutex> l(g_mx);
    auto it = g_socks.find(from);
    if (it != g_socks.end()) g_socks[to] = it->second;
}

// ---------------- addresses: layouts match Linux, only AF_INET6 differs (10 vs 23) ----------------
enum { L_AF_INET6 = 10 };
static int host_family(int f) { return f == L_AF_INET6 ? AF_INET6 : f; }
static int guest_family(int f) { return f == AF_INET6 ? L_AF_INET6 : f; }
static const sockaddr* to_host(const void* a, unsigned len, sockaddr_storage& ss) {
    if (!a) return nullptr;
    memset(&ss, 0, sizeof ss);
    memcpy(&ss, a, std::min<size_t>(len, sizeof ss));
    ss.ss_family = host_family(ss.ss_family);
    return (const sockaddr*)&ss;
}
static void to_guest(const void* h, int hlen, void* out, unsigned* outlen) {
    if (!out || !outlen) return;
    if (hlen <= 0 || hlen >= (int)sizeof(sockaddr_storage)) { *outlen = 0; return; } // no address (e.g. recvfrom on TCP)
    sockaddr_storage ss;
    memcpy(&ss, h, hlen);
    ss.ss_family = guest_family(ss.ss_family);
    memcpy(out, &ss, std::min<unsigned>(*outlen, hlen));
    *outlen = hlen;
}

// ---------------- socket calls ----------------
static GAPI int g_socket(int family, int type, int proto) {
    if (family != AF_INET && family != L_AF_INET6) {
        LOG_ONCE("socket(family %d) -> EAFNOSUPPORT (only IPv4/IPv6)", family); // shortcut: no AF_UNIX/netlink, add when a caller needs it
        return fail(97);
    }
    SOCKET s = socket(host_family(family), type & 0xf, proto);
    if (s == INVALID_SOCKET) return fail_wsa();
    DWORD off = 0, n;
    if (family == L_AF_INET6) setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&off, sizeof off); // Linux default: dual-stack
    if ((type & 0xf) == SOCK_DGRAM) WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &n, nullptr, nullptr); // no ICMP resets on recvfrom, like Linux
    return new_fd(s, type & 04000); // SOCK_NONBLOCK
}
static GAPI int g_connect(int fd, const void* a, unsigned len) {
    SOCK(fd);
    sockaddr_storage ss;
    if (!connect(s, to_host(a, len, ss), len)) return 0;
    int w = WSAGetLastError();
    return fail(w == WSAEWOULDBLOCK ? 115 : wsa_errno(w)); // EINPROGRESS like Linux
}
static GAPI int g_bind(int fd, const void* a, unsigned len) { SOCK(fd); sockaddr_storage ss; return bind(s, to_host(a, len, ss), len) ? fail_wsa() : 0; }
static GAPI int g_listen(int fd, int backlog) { SOCK(fd); return listen(s, backlog) ? fail_wsa() : 0; }
static GAPI int g_accept(int fd, void* a, unsigned* alen) {
    SOCK(fd);
    sockaddr_storage ss;
    int hl = sizeof ss;
    SOCKET c = accept(s, (sockaddr*)&ss, &hl);
    if (c == INVALID_SOCKET) return fail_wsa();
    to_guest(&ss, hl, a, alen);
    return new_fd(c, false);
}
static GAPI int g_shutdown(int fd, int how) { SOCK(fd); return shutdown(s, how) ? fail_wsa() : 0; } // SHUT_* == SD_*
static GAPI int g_getsockname(int fd, void* a, unsigned* alen) {
    SOCK(fd);
    sockaddr_storage ss;
    int hl = sizeof ss;
    if (getsockname(s, (sockaddr*)&ss, &hl)) return fail_wsa();
    to_guest(&ss, hl, a, alen);
    return 0;
}
static GAPI int g_getpeername(int fd, void* a, unsigned* alen) {
    SOCK(fd);
    sockaddr_storage ss;
    int hl = sizeof ss;
    if (getpeername(s, (sockaddr*)&ss, &hl)) return fail_wsa();
    to_guest(&ss, hl, a, alen);
    return 0;
}

// MSG_OOB/PEEK/DONTROUTE match; MSG_WAITALL moves; MSG_NOSIGNAL needs nothing (no SIGPIPE on Windows)
static int win_flags(int f) { return (f & 7) | (f & 0x100 ? MSG_WAITALL : 0); }
// MSG_DONTWAIT has no Winsock twin: on a blocking socket ask select() first
static bool would_block(SOCKET s, int fd, int flags, bool write) {
    bool nb = false;
    sock_of(fd, &nb);
    if (!(flags & 0x40) || nb) return false;
    fd_set f;
    FD_ZERO(&f);
    FD_SET(s, &f);
    timeval tv{0, 0};
    return select(0, write ? nullptr : &f, write ? &f : nullptr, nullptr, &tv) <= 0;
}
static GAPI int64_t g_sendto(int fd, const void* b, size_t n, int flags, const void* a, unsigned alen) {
    SOCK(fd);
    if (would_block(s, fd, flags, true)) return fail(11);
    sockaddr_storage ss;
    int r = sendto(s, (const char*)b, (int)std::min<size_t>(n, INT_MAX), win_flags(flags), to_host(a, alen, ss), a ? alen : 0);
    return r < 0 ? fail_wsa() : r;
}
static GAPI int64_t g_send(int fd, const void* b, size_t n, int flags) { return g_sendto(fd, b, n, flags, nullptr, 0); }
static GAPI int64_t g_recvfrom(int fd, void* b, size_t n, int flags, void* a, unsigned* alen) {
    SOCK(fd);
    if (would_block(s, fd, flags, false)) return fail(11);
    sockaddr_storage ss;
    int hl = sizeof ss;
    int r = recvfrom(s, (char*)b, (int)std::min<size_t>(n, INT_MAX), win_flags(flags), a ? (sockaddr*)&ss : nullptr, a ? &hl : nullptr);
    if (r < 0 && WSAGetLastError() == WSAEMSGSIZE) r = (int)n; // Linux truncates datagrams without an error
    if (r < 0) return fail_wsa();
    to_guest(&ss, hl, a, alen);
    return r;
}
static GAPI int64_t g_recv(int fd, void* b, size_t n, int flags) { return g_recvfrom(fd, b, n, flags, nullptr, nullptr); }

struct g_iovec { void* base; size_t len; };
struct g_msghdr { void* name; unsigned namelen; g_iovec* iov; size_t iovlen; void* control; size_t controllen; int flags; };
struct g_cmsghdr { size_t len; int level, type; };
static_assert(sizeof(g_msghdr) == 56, "bionic x86_64 msghdr");
static GAPI int64_t g_recvmsg(int fd, g_msghdr* m, int flags) {
    SOCK(fd);
    if (would_block(s, fd, flags, false)) return fail(11);
    std::vector<WSABUF> bufs(m->iovlen);
    size_t total = 0;
    for (size_t i = 0; i < m->iovlen; i++) { bufs[i] = {(ULONG)m->iov[i].len, (char*)m->iov[i].base}; total += m->iov[i].len; }
    sockaddr_storage ss;
    int hl = sizeof ss;
    DWORD got = 0, fl = win_flags(flags);
    int r = WSARecvFrom(s, bufs.data(), (DWORD)bufs.size(), &got, &fl, m->name ? (sockaddr*)&ss : nullptr, m->name ? &hl : nullptr, nullptr, nullptr);
    m->flags = 0;
    if (r && WSAGetLastError() == WSAEMSGSIZE) { r = 0; got = (DWORD)total; m->flags = 0x20; } // MSG_TRUNC
    if (r) return fail_wsa();
    to_guest(&ss, hl, m->name, &m->namelen);
    m->controllen = 0; // shortcut: no ancillary data (timestamps, ECN, pktinfo); use WSARecvMsg when a caller needs it
    return got;
}
// 1.26.70+: sendmmsg/recvmmsg, one datagram per call like upstream libc-shim
struct g_mmsghdr { g_msghdr hdr; unsigned len; };
static_assert(sizeof(g_mmsghdr) == 64, "bionic x86_64 mmsghdr");
static GAPI int g_sendmmsg(int fd, g_mmsghdr* v, unsigned n, int flags) {
    SOCK(fd);
    for (unsigned i = 0; i < n; i++) {
        g_msghdr* m = &v[i].hdr;
        if (would_block(s, fd, flags, true)) return i ? (int)i : fail(11);
        std::vector<WSABUF> bufs(m->iovlen);
        for (size_t j = 0; j < m->iovlen; j++) bufs[j] = {(ULONG)m->iov[j].len, (char*)m->iov[j].base};
        sockaddr_storage ss;
        DWORD sent = 0;
        if (WSASendTo(s, bufs.data(), (DWORD)bufs.size(), &sent, win_flags(flags), m->name ? to_host(m->name, m->namelen, ss) : nullptr,
                      m->name ? (int)m->namelen : 0, nullptr, nullptr))
            return i ? (int)i : fail_wsa();
        v[i].len = sent;
    }
    return (int)n;
}
// shortcut: after the first datagram only what is already queued is read, the timeout is ignored; fine for the game's polling reads
static GAPI int g_recvmmsg(int fd, g_mmsghdr* v, unsigned n, int flags, const void*) {
    for (unsigned i = 0; i < n; i++) {
        int64_t r = g_recvmsg(fd, &v[i].hdr, i ? flags | 0x40 : flags);   // MSG_DONTWAIT after the first
        if (r < 0) return i ? (int)i : -1;
        v[i].len = (unsigned)r;
    }
    return (int)n;
}
static GAPI g_cmsghdr* g_cmsg_nxthdr(g_msghdr* m, g_cmsghdr* c) {
    auto next = (g_cmsghdr*)((char*)c + ((c->len + 7) & ~(size_t)7));
    return (size_t)((char*)(next + 1) - (char*)m->control) > m->controllen ? nullptr : next;
}

// ---------------- socket options: Linux (level, name) -> Winsock ----------------
struct OptMap { int l, o, wl, wo; };
static const OptMap k_opts[] = {
    {1, 2, SOL_SOCKET, SO_REUSEADDR}, {1, 15, SOL_SOCKET, SO_REUSEADDR}, // SO_REUSEPORT: Windows' SO_REUSEADDR is the closest
    {1, 3, SOL_SOCKET, SO_TYPE}, {1, 4, SOL_SOCKET, SO_ERROR}, {1, 5, SOL_SOCKET, SO_DONTROUTE}, {1, 6, SOL_SOCKET, SO_BROADCAST},
    {1, 7, SOL_SOCKET, SO_SNDBUF}, {1, 8, SOL_SOCKET, SO_RCVBUF}, {1, 9, SOL_SOCKET, SO_KEEPALIVE}, {1, 10, SOL_SOCKET, SO_OOBINLINE},
    {1, 13, SOL_SOCKET, SO_LINGER}, {1, 20, SOL_SOCKET, SO_RCVTIMEO}, {1, 21, SOL_SOCKET, SO_SNDTIMEO}, {1, 30, SOL_SOCKET, SO_ACCEPTCONN},
    {0, 1, IPPROTO_IP, IP_TOS}, {0, 2, IPPROTO_IP, IP_TTL}, {0, 10, IPPROTO_IP, IP_DONTFRAGMENT}, {0, 32, IPPROTO_IP, IP_MULTICAST_IF},
    {0, 33, IPPROTO_IP, IP_MULTICAST_TTL}, {0, 34, IPPROTO_IP, IP_MULTICAST_LOOP}, {0, 35, IPPROTO_IP, IP_ADD_MEMBERSHIP},
    {0, 36, IPPROTO_IP, IP_DROP_MEMBERSHIP}, {41, 16, IPPROTO_IPV6, IPV6_UNICAST_HOPS}, {41, 17, IPPROTO_IPV6, IPV6_MULTICAST_IF},
    {41, 18, IPPROTO_IPV6, IPV6_MULTICAST_HOPS}, {41, 19, IPPROTO_IPV6, IPV6_MULTICAST_LOOP}, {41, 20, IPPROTO_IPV6, IPV6_ADD_MEMBERSHIP},
    {41, 21, IPPROTO_IPV6, IPV6_DROP_MEMBERSHIP}, {41, 23, IPPROTO_IPV6, IPV6_DONTFRAG}, {41, 26, IPPROTO_IPV6, IPV6_V6ONLY},
    {41, 67, IPPROTO_IPV6, IPV6_TCLASS}, {6, 1, IPPROTO_TCP, TCP_NODELAY}, {6, 2, IPPROTO_TCP, TCP_MAXSEG}, {6, 4, IPPROTO_TCP, TCP_KEEPIDLE},
    {6, 5, IPPROTO_TCP, TCP_KEEPINTVL}, {6, 6, IPPROTO_TCP, TCP_KEEPCNT}};
static const OptMap* find_opt(int level, int opt) {
    for (auto& m : k_opts) if (m.l == level && m.o == opt) return &m;
    return nullptr;
}
struct g_timeval { int64_t sec, usec; };
static GAPI int g_setsockopt(int fd, int level, int opt, const void* v, unsigned len) {
    SOCK(fd);
    const OptMap* m = find_opt(level, opt);
    if (!m) {
        // shortcut: Linux-only options (SO_TIMESTAMP, IP_RECVERR, IP_PKTINFO, ...) are accepted and ignored; map one when a caller depends on it
        LOG_ONCE("setsockopt(level %d, opt %d) has no Winsock twin: ignored", level, opt);
        return 0;
    }
    int iv = len >= 4 ? *(const int*)v : len ? *(const uint8_t*)v : 0; // Linux also takes 1-byte multicast ttl/loop
    const char* p = (const char*)&iv;
    int plen = sizeof iv;
    DWORD ms;
    linger lg;
    if (m->wo == SO_RCVTIMEO || m->wo == SO_SNDTIMEO) { auto t = (const g_timeval*)v; ms = (DWORD)(t->sec * 1000 + t->usec / 1000); p = (const char*)&ms; plen = sizeof ms; }
    else if (m->wo == SO_LINGER) { lg.l_onoff = (u_short)((const int*)v)[0]; lg.l_linger = (u_short)((const int*)v)[1]; p = (const char*)&lg; plen = sizeof lg; }
    else if (level == 0 && opt == 10) iv = iv >= 2;               // IP_MTU_DISCOVER DO/PROBE -> don't fragment
    else if (level == 41 && opt == 23) iv = iv >= 2;              // IPV6_MTU_DISCOVER likewise
    else if (len > 4) { p = (const char*)v; plen = (int)len; }      // ip_mreq / ipv6_mreq: same layouts
    return setsockopt(s, m->wl, m->wo, p, plen) ? fail_wsa() : 0;
}
static GAPI int g_getsockopt(int fd, int level, int opt, void* v, unsigned* len) {
    SOCK(fd);
    const OptMap* m = find_opt(level, opt);
    if (!m) { LOG_ONCE("getsockopt(level %d, opt %d) has no Winsock twin: ENOPROTOOPT", level, opt); return fail(92); }
    char buf[64] = {};
    int blen = sizeof buf;
    if (getsockopt(s, m->wl, m->wo, buf, &blen)) return fail_wsa();
    int iv = *(int*)buf;
    if (m->wo == SO_RCVTIMEO || m->wo == SO_SNDTIMEO) {
        g_timeval t{iv / 1000, (iv % 1000) * 1000};
        memcpy(v, &t, std::min<unsigned>(*len, sizeof t)); *len = sizeof t;
        return 0;
    }
    if (m->wo == SO_LINGER) { auto lg = (linger*)buf; iv = lg->l_onoff; int pair[2] = {iv, lg->l_linger}; memcpy(v, pair, std::min<unsigned>(*len, 8)); *len = 8; return 0; }
    if (m->wo == SO_ERROR && iv) iv = wsa_errno(iv);
    if (m->wo == SO_TYPE || m->wo == SO_ERROR || blen <= 4) { memcpy(v, &iv, std::min<unsigned>(*len, 4)); *len = 4; return 0; }
    memcpy(v, buf, std::min<unsigned>(*len, blen));
    *len = blen;
    return 0;
}

// read/write/fcntl/ioctl on socket fds (shim_libc asks net_is_socket first)
int64_t net_rw(int fd, void* b, size_t n, bool write) { return write ? g_sendto(fd, b, n, 0, nullptr, 0) : g_recvfrom(fd, b, n, 0, nullptr, nullptr); }
int net_fcntl(int fd, int cmd, long long arg) {
    bool nb = false;
    SOCKET s = sock_of(fd, &nb);
    if (cmd == 3) return 2 | (nb ? 04000 : 0);                   // F_GETFL: O_RDWR [| O_NONBLOCK]
    if (cmd == 4) return set_nonblock(s, fd, arg & 04000);       // F_SETFL
    return 0;                                                    // F_GETFD/F_SETFD: no exec, nothing to do
}
static GAPI int g_ioctl(int fd, unsigned long long req, int* arg) {
    unsigned r = (unsigned)req;
    SOCKET s = sock_of(fd);
    if (s != INVALID_SOCKET && r == 0x5421) return set_nonblock(s, fd, *arg); // FIONBIO
    if (r == 0x541B) {                                                          // FIONREAD
        u_long v = 0;
        DWORD avail = 0;
        if (s != INVALID_SOCKET) { if (ioctlsocket(s, FIONREAD, &v)) return fail_wsa(); }
        else if (PeekNamedPipe((HANDLE)_get_osfhandle(fd), nullptr, 0, nullptr, &avail, nullptr)) v = avail;
        *arg = (int)v;
        return 0;
    }
    LOG_ONCE("ioctl(fd %d, 0x%x) -> ENOTTY", fd, r);
    return fail(25);
}

// ---------------- readiness: sockets through select(), pipes through PeekNamedPipe ----------------
enum { P_IN = 1, P_PRI = 2, P_OUT = 4, P_ERR = 8, P_HUP = 0x10, P_NVAL = 0x20, P_IN_ANY = P_IN | 0x40, P_OUT_ANY = P_OUT | 0x100 };
struct g_pollfd { int fd; short events, revents; };
// one look at all fds; select() waits up to wait_ms for sockets (at most 1 ms when pipes need polling too)
static int poll_once(g_pollfd* p, size_t n, int wait_ms) {
    fd_set r, w, e;
    FD_ZERO(&r); FD_ZERO(&w); FD_ZERO(&e);
    std::vector<SOCKET> socks(n, INVALID_SOCKET);
    int ready = 0, nsock = 0, other = 0;
    for (size_t i = 0; i < n; i++) {
        p[i].revents = 0;
        if (p[i].fd < 0) continue;
        SOCKET s = socks[i] = sock_of(p[i].fd);
        if (s != INVALID_SOCKET) {
            if (p[i].events & (P_IN_ANY | P_PRI)) FD_SET(s, &r);
            if (p[i].events & P_OUT_ANY) FD_SET(s, &w);
            FD_SET(s, &e);
            nsock++;
            continue;
        }
        other++;
        HANDLE h = (HANDLE)_get_osfhandle(p[i].fd);
        DWORD avail = 0;
        if (h == INVALID_HANDLE_VALUE) p[i].revents = P_NVAL;
        else if (GetFileType(h) != FILE_TYPE_PIPE) p[i].revents = p[i].events & (P_IN_ANY | P_OUT_ANY);
        else if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) p[i].revents = P_HUP;          // writer gone
        else p[i].revents = (avail ? p[i].events & P_IN_ANY : 0) | (p[i].events & P_OUT_ANY);       // pipes count as writable
        if (p[i].revents) ready++;
    }
    if (!nsock) {
        if (!ready && wait_ms > 0) Sleep(1);
        return ready;
    }
    int ms = ready ? 0 : other ? std::min(wait_ms, 1) : wait_ms;
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    if (select(0, &r, &w, &e, &tv) == SOCKET_ERROR) {
        // an fd closed under us: report the dead sockets, leave the others for the next round
        int type, tl = sizeof type, dead = 0;
        for (size_t i = 0; i < n; i++)
            if (socks[i] != INVALID_SOCKET && getsockopt(socks[i], SOL_SOCKET, SO_TYPE, (char*)&type, &tl)) { p[i].revents = P_NVAL; dead++; }
        if (!dead) Sleep(1);
        return ready + dead;
    }
    for (size_t i = 0; i < n; i++) {
        SOCKET s = socks[i];
        if (s == INVALID_SOCKET) continue;
        if (FD_ISSET(s, &r)) p[i].revents |= p[i].events & P_IN_ANY;
        if (FD_ISSET(s, &w)) p[i].revents |= p[i].events & P_OUT_ANY;
        if (FD_ISSET(s, &e)) p[i].revents |= P_ERR | P_HUP; // shortcut: exceptfds = failed connect; OOB data (unused here) would look the same
        if (p[i].revents) ready++;
    }
    return ready;
}
static int deadline_left(ULONGLONG end, int timeout, int cap) {
    if (timeout < 0) return cap;
    ULONGLONG now = GetTickCount64();
    return (int)std::min<ULONGLONG>(end > now ? end - now : 0, cap);
}
static GAPI int g_poll(g_pollfd* p, uint64_t n, int timeout) {
    ULONGLONG end = GetTickCount64() + (timeout < 0 ? 0 : timeout);
    for (;;) {
        int r = poll_once(p, n, deadline_left(end, timeout, 100));
        if (r || (timeout >= 0 && GetTickCount64() >= end)) return r;
    }
}
static GAPI int g_poll_chk(g_pollfd* p, uint64_t n, int timeout, size_t) { return g_poll(p, n, timeout); }

// select() over the same machinery; bionic fd_set is a 1024-bit mask of 64-bit words
static bool fd_bit(const uint64_t* s, int fd) { return s && (s[fd / 64] >> (fd % 64)) & 1; }
static void fd_put(uint64_t* s, int fd, bool on) { if (s) { if (on) s[fd / 64] |= 1ULL << (fd % 64); else s[fd / 64] &= ~(1ULL << (fd % 64)); } }
static GAPI int g_select(int nfds, uint64_t* rs, uint64_t* ws, uint64_t* es, g_timeval* tv) {
    std::vector<g_pollfd> p;
    for (int fd = 0; fd < std::min(nfds, 1024); fd++) {
        short ev = (fd_bit(rs, fd) ? P_IN : 0) | (fd_bit(ws, fd) ? P_OUT : 0) | (fd_bit(es, fd) ? P_PRI : 0);
        if (ev) p.push_back({fd, ev, 0});
    }
    int r = g_poll(p.data(), p.size(), tv ? (int)(tv->sec * 1000 + tv->usec / 1000) : -1);
    int count = 0;
    for (auto& q : p) {
        bool rd = (q.events & P_IN) && (q.revents & (P_IN | P_HUP | P_ERR | P_NVAL)); // EOF and errors read as readable on Linux
        bool wr = (q.events & P_OUT) && (q.revents & (P_OUT | P_ERR | P_NVAL));
        bool ex = (q.events & P_PRI) && (q.revents & P_PRI);
        fd_put(rs, q.fd, rd); fd_put(ws, q.fd, wr); fd_put(es, q.fd, ex);
        count += rd + wr + ex;
    }
    return r < 0 ? -1 : count;
}
static bool fd_ok(int fd) { if (fd >= 0 && fd < 1024) return true; LOG_ONCE("FD_SET/ISSET/CLR with fd %d outside fd_set", fd); return false; }
static GAPI void g_fd_set_chk(int fd, uint64_t* s, size_t) { if (fd_ok(fd)) fd_put(s, fd, true); }
static GAPI void g_fd_clr_chk(int fd, uint64_t* s, size_t) { if (fd_ok(fd)) fd_put(s, fd, false); }
static GAPI int g_fd_isset_chk(int fd, const uint64_t* s, size_t) { return fd_ok(fd) && fd_bit(s, fd); }

// epoll: an interest list per epoll fd, waited on through poll_once (level-triggered)
enum { EP_ONESHOT = 1u << 30, EP_ET = 1u << 31 };
static GAPI int g_epoll_create(int) {
    int fd = _wopen(L"NUL", _O_RDONLY | _O_BINARY | _O_NOINHERIT);
    if (fd < 0) return fail(24);
    std::lock_guard<std::mutex> l(g_mx);
    g_epolls[fd].clear();
    return fd;
}
static GAPI int g_epoll_ctl(int ep, int op, int fd, const g_epoll_event* ev) {
    if (ev && (ev->events & EP_ET)) LOG_ONCE("epoll_ctl with EPOLLET: served level-triggered");
    std::lock_guard<std::mutex> l(g_mx);
    auto it = g_epolls.find(ep);
    if (it == g_epolls.end()) return fail(9);
    bool has = it->second.count(fd);
    if (op == 1) { if (has) return fail(17); it->second[fd] = *ev; }      // ADD, EEXIST
    else if (op == 3) { if (!has) return fail(2); it->second[fd] = *ev; } // MOD, ENOENT
    else if (op == 2) { if (!has) return fail(2); it->second.erase(fd); } // DEL
    else return fail(22);
    return 0;
}
static GAPI int g_epoll_wait(int ep, g_epoll_event* out, int max, int timeout) {
    ULONGLONG end = GetTickCount64() + (timeout < 0 ? 0 : timeout);
    std::vector<g_pollfd> p;
    std::vector<g_epoll_event> evs;
    for (;;) {
        p.clear(); evs.clear();
        {
            std::lock_guard<std::mutex> l(g_mx);
            auto it = g_epolls.find(ep);
            if (it == g_epolls.end()) return fail(9);
            for (auto& f : it->second)
                if (f.second.events) { p.push_back({f.first, (short)(f.second.events & 0xffff), 0}); evs.push_back(f.second); }
        }
        // short rounds: fds added by other threads meanwhile are picked up in the next one
        int left = deadline_left(end, timeout, 20);
        int r = p.empty() ? (Sleep(left ? left : 0), 0) : poll_once(p.data(), p.size(), left);
        int n = 0;
        for (size_t i = 0; r && i < p.size() && n < max; i++) {
            if (!p[i].revents) continue;
            out[n++] = {(uint32_t)(p[i].revents & P_NVAL ? P_ERR : p[i].revents & 0xffff), evs[i].data};
            if (evs[i].events & EP_ONESHOT) {
                std::lock_guard<std::mutex> l(g_mx);
                auto it = g_epolls.find(ep);
                if (it != g_epolls.end() && it->second.count(p[i].fd)) it->second[p[i].fd].events = 0; // disabled until EPOLL_CTL_MOD
            }
        }
        if (n || (timeout >= 0 && GetTickCount64() >= end)) return n;
    }
}
static GAPI int g_epoll_pwait(int ep, g_epoll_event* out, int max, int timeout, const void*) { return g_epoll_wait(ep, out, max, timeout); }

// ---------------- names and addresses ----------------
struct g_addrinfo { int flags, family, socktype, protocol; unsigned addrlen; char* canonname; void* addr; g_addrinfo* next; };
static_assert(sizeof(g_addrinfo) == 48, "bionic x86_64 addrinfo");
struct AiEntry { g_addrinfo ai; sockaddr_storage addr; }; // one block per entry, ai first so free() takes it
static int eai(int w) {
    switch (w) {
    case 0: return 0;
    case WSATRY_AGAIN: return 2;          // EAI_AGAIN
    case WSAEINVAL: return 3;             // EAI_BADFLAGS
    case WSAEAFNOSUPPORT: return 5;       // EAI_FAMILY
    case WSA_NOT_ENOUGH_MEMORY: return 6; // EAI_MEMORY
    case WSAHOST_NOT_FOUND: case WSANO_DATA: return 8; // EAI_NONAME
    case WSATYPE_NOT_FOUND: return 9;     // EAI_SERVICE
    case WSAESOCKTNOSUPPORT: return 10;   // EAI_SOCKTYPE
    default: return 4;                    // EAI_FAIL
    }
}
static GAPI void g_freeaddrinfo(g_addrinfo* a) { while (a) { g_addrinfo* n = a->next; free(a->canonname); free(a); a = n; } }
static GAPI int g_getaddrinfo(const char* node, const char* service, const g_addrinfo* hints, g_addrinfo** res) {
    addrinfo h{}, *r = nullptr; // AI_* flags have the same values on both sides
    if (hints) { h.ai_flags = hints->flags; h.ai_family = host_family(hints->family); h.ai_socktype = hints->socktype; h.ai_protocol = hints->protocol; }
    int e = getaddrinfo(node, service, hints ? &h : nullptr, &r);
    if (e) { LOG_ONCE("getaddrinfo(%s, %s) -> WSA %d", node ? node : "NULL", service ? service : "NULL", e); return eai(e); }
    g_addrinfo* head = nullptr;
    g_addrinfo** tail = &head;
    for (addrinfo* q = r; q; q = q->ai_next) {
        auto a = (AiEntry*)calloc(1, sizeof(AiEntry));
        unsigned len = sizeof a->addr;
        to_guest(q->ai_addr, (int)q->ai_addrlen, &a->addr, &len);
        a->ai = {q->ai_flags, guest_family(q->ai_family), q->ai_socktype, q->ai_protocol, len, q->ai_canonname ? _strdup(q->ai_canonname) : nullptr, &a->addr, nullptr};
        *tail = &a->ai;
        tail = &a->ai.next;
    }
    freeaddrinfo(r);
    *res = head;
    return 0;
}
static GAPI const char* g_gai_strerror(int e) {
    static const char* m[] = {"Success", "Address family for hostname not supported", "Temporary failure in name resolution",
                              "Invalid value for ai_flags", "Non-recoverable failure in name resolution", "ai_family not supported",
                              "Memory allocation failure", "No address associated with hostname", "hostname nor servname provided, or not known",
                              "servname not supported for ai_socktype", "ai_socktype not supported", "System error returned in errno",
                              "Invalid value for hints", "Resolved protocol is unknown", "Argument buffer overflow"};
    return e >= 0 && e < 15 ? m[e] : "Unknown error";
}
static GAPI int g_getnameinfo(const void* sa, unsigned salen, char* host, unsigned hostlen, char* serv, unsigned servlen, int flags) {
    sockaddr_storage ss; // NI_* flags match
    return eai(getnameinfo(to_host(sa, salen, ss), salen, host, hostlen, serv, servlen, flags));
}
struct g_hostent { char* name; char** aliases; int addrtype, length; char** addr_list; };
static GAPI g_hostent* g_gethostbyname(const char* name) {
    hostent* h = gethostbyname(name); // shortcut: h_errno is not set
    if (!h) return nullptr;
    thread_local struct { g_hostent he; char name[256]; char addr[16][16]; char* list[17]; char* alias[1]; } t;
    snprintf(t.name, sizeof t.name, "%s", h->h_name ? h->h_name : name);
    int n = 0;
    for (; h->h_addr_list[n] && n < 16 && h->h_length <= 16; n++) { memcpy(t.addr[n], h->h_addr_list[n], h->h_length); t.list[n] = t.addr[n]; }
    t.list[n] = nullptr;
    t.alias[0] = nullptr;
    t.he = {t.name, t.alias, guest_family(h->h_addrtype), h->h_length, t.list};
    return &t.he;
}
static GAPI const char* g_inet_ntop(int af, const void* src, char* dst, unsigned size) {
    const char* r = inet_ntop(host_family(af), src, dst, size);
    if (!r) fail_wsa();
    return r;
}
static GAPI int g_inet_pton(int af, const char* src, void* dst) { int r = inet_pton(host_family(af), src, dst); if (r < 0) fail_wsa(); return r; }
static GAPI char* g_inet_ntoa(uint32_t a) { in_addr x; x.s_addr = a; return inet_ntoa(x); }
static GAPI char* g_if_indextoname(unsigned idx, char* out) {
    char name[NDIS_IF_MAX_STRING_SIZE + 1];   // Windows writes up to 257 bytes, Linux callers give IF_NAMESIZE (16)
    if (!if_indextoname(idx, name)) { fail(6); return nullptr; } // ENXIO
    snprintf(out, 16, "%s", name);
    return out;
}

// getifaddrs: the mod points webrtc's own (netlink) getifaddrs at this one
struct g_ifaddrs { g_ifaddrs* next; char* name; unsigned flags; void* addr; void* netmask; void* broadaddr; void* data; };
static_assert(sizeof(g_ifaddrs) == 56, "bionic x86_64 ifaddrs");
struct IfaEntry { g_ifaddrs ifa; sockaddr_storage addr, mask; char name[16]; };
static GAPI void g_freeifaddrs(g_ifaddrs* a) { while (a) { g_ifaddrs* n = a->next; free(a); a = n; } }
static GAPI int g_getifaddrs(g_ifaddrs** out) {
    std::vector<char> buf;
    ULONG size = 16384;
    DWORD r;
    do { buf.resize(size); r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &size); }
    while (r == ERROR_BUFFER_OVERFLOW);
    if (r != NO_ERROR) { LOG_ONCE("GetAdaptersAddresses -> %lu", r); *out = nullptr; return fail(5); }
    g_ifaddrs* head = nullptr;
    g_ifaddrs** tail = &head;
    for (auto a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next)
        for (auto u = a->FirstUnicastAddress; u; u = u->Next) {
            auto e = (IfaEntry*)calloc(1, sizeof(IfaEntry));
            bool v6 = u->Address.lpSockaddr->sa_family == AF_INET6;
            if (!g_if_indextoname(a->IfIndex ? a->IfIndex : a->Ipv6IfIndex, e->name)) snprintf(e->name, sizeof e->name, "if%lu", a->IfIndex);
            unsigned len = sizeof e->addr;
            to_guest(u->Address.lpSockaddr, u->Address.iSockaddrLength, &e->addr, &len);
            // netmask from the prefix length, same family
            uint8_t* m = v6 ? (uint8_t*)&((sockaddr_in6*)&e->mask)->sin6_addr : (uint8_t*)&((sockaddr_in*)&e->mask)->sin_addr;
            for (unsigned bit = 0; bit < u->OnLinkPrefixLength && bit < (v6 ? 128u : 32u); bit++) m[bit / 8] |= 0x80 >> (bit % 8);
            e->mask.ss_family = guest_family(u->Address.lpSockaddr->sa_family);
            bool up = a->OperStatus == IfOperStatusUp, loop = a->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
            e->ifa.flags = (up ? 0x1 | 0x40 : 0) | (loop ? 0x8 : 0) | (a->Flags & IP_ADAPTER_NO_MULTICAST ? 0 : 0x1000); // IFF_UP|RUNNING, LOOPBACK, MULTICAST
            e->ifa.name = e->name;
            e->ifa.addr = &e->addr;
            e->ifa.netmask = &e->mask;
            *tail = &e->ifa;
            tail = &e->ifa.next;
        }
    *out = head;
    return 0;
}

// self-check of the guest-facing (Linux) side on loopback; LUMEN_NET_SELFTEST=1 runs it at start-up
static int selftest() {
#define CHECK(c) if (!(c)) { lumen_log("net selftest FAILED line %d: %s (errno %d)", __LINE__, #c, *lumen_guest_errno()); return 1; }
    // TCP over ::1: non-blocking connect, epoll on a listening socket and a pipe, poll, select, MSG_DONTWAIT
    uint8_t a6[28] = {L_AF_INET6};
    a6[23] = 1;                                                  // sin6_addr = ::1, port 0
    unsigned al = sizeof a6;
    int l = g_socket(L_AF_INET6, SOCK_STREAM, 0);
    CHECK(l >= 0 && !g_bind(l, a6, 28) && !g_listen(l, 4) && !g_getsockname(l, a6, &al) && al == 28 && a6[0] == L_AF_INET6);
    int c = g_socket(L_AF_INET6, SOCK_STREAM | 04000, 0);
    CHECK(c >= 0 && g_connect(c, a6, 28) == -1 && *lumen_guest_errno() == 115);
    int pp[2];
    CHECK(!_pipe(pp, 4096, _O_BINARY));
    int ep = g_epoll_create(1);
    g_epoll_event ev{P_IN, 7}, pv{P_IN, 8}, out[2];
    CHECK(!g_epoll_ctl(ep, 1, l, &ev) && !g_epoll_ctl(ep, 1, pp[0], &pv) && g_epoll_wait(ep, out, 2, 3000) == 1 && out[0].data == 7);
    int s = g_accept(l, nullptr, nullptr);
    CHECK(s >= 0 && _write(pp[1], "p", 1) == 1);
    CHECK(!g_epoll_ctl(ep, 2, l, nullptr) && g_epoll_wait(ep, out, 2, 3000) == 1 && out[0].data == 8);
    g_pollfd pw{c, P_OUT, 0};
    CHECK(g_poll(&pw, 1, 3000) == 1 && (pw.revents & P_OUT) && g_send(c, "hi", 2, 0) == 2);
    uint64_t rs[16] = {};
    g_fd_set_chk(s, rs, 0);
    g_timeval tv{3, 0};
    char b[4];
    CHECK(g_select(s + 1, rs, nullptr, nullptr, &tv) == 1 && g_fd_isset_chk(s, rs, 0) && g_recv(s, b, 4, 0) == 2 && !memcmp(b, "hi", 2));
    CHECK(g_recv(s, b, 4, 0x40) == -1 && *lumen_guest_errno() == 11); // blocking socket + MSG_DONTWAIT
    // UDP over 127.0.0.1 from getaddrinfo, recvmsg with the peer address
    g_addrinfo hints{}, *res = nullptr;
    hints.family = 2;
    hints.socktype = SOCK_DGRAM;
    CHECK(!g_getaddrinfo("127.0.0.1", "0", &hints, &res) && res && res->family == 2 && res->addrlen == 16);
    int u = g_socket(2, SOCK_DGRAM, 0);
    uint8_t ua[16], from[32];
    al = sizeof ua;
    CHECK(u >= 0 && !g_bind(u, res->addr, res->addrlen) && !g_getsockname(u, ua, &al) && g_sendto(u, "udp", 3, 0, ua, al) == 3);
    g_iovec iov{b, sizeof b};
    g_msghdr mh{from, sizeof from, &iov, 1, nullptr, 0, 0};
    CHECK(g_recvmsg(u, &mh, 0) == 3 && mh.namelen == 16 && !memcmp(from, ua, 16) && !memcmp(b, "udp", 3));
    g_freeaddrinfo(res);
    for (int fd : {l, c, s, u, ep, pp[0], pp[1]}) { net_close(fd); _close(fd); }
    lumen_log("net selftest: ok");
    return 0;
#undef CHECK
}

// ---------------- LUMEN_NET_TRACE=1: one log line per socket call (fd, args, result/errno) ----------------
static std::string astr(const void* a, unsigned len) {
    if (!a || len < 4) return "-";
    auto b = (const uint8_t*)a;
    int fam = *(const uint16_t*)a, port = b[2] << 8 | b[3];
    char ip[64] = "?";
    if (fam == 2 && len >= 8) inet_ntop(AF_INET, b + 4, ip, sizeof ip);
    else if (fam == L_AF_INET6 && len >= 24) inet_ntop(AF_INET6, b + 8, ip, sizeof ip);
    else snprintf(ip, sizeof ip, "fam%d", fam);
    char out[96];
    snprintf(out, sizeof out, fam == L_AF_INET6 ? "[%s]:%d" : "%s:%d", ip, port);
    return out;
}
static int te(int64_t r) { return r < 0 ? *lumen_guest_errno() : 0; }
#define TR(...) lumen_log(__VA_ARGS__)
static GAPI int t_socket(int f, int t, int p) { int r = g_socket(f, t, p); TR("net socket(%d, 0x%x, %d) = %d e%d", f, t, p, r, te(r)); return r; }
static GAPI int t_connect(int fd, const void* a, unsigned l) { int r = g_connect(fd, a, l); TR("net connect(%d, %s) = %d e%d", fd, astr(a, l).c_str(), r, te(r)); return r; }
static GAPI int t_bind(int fd, const void* a, unsigned l) { int r = g_bind(fd, a, l); TR("net bind(%d, %s) = %d e%d", fd, astr(a, l).c_str(), r, te(r)); return r; }
static GAPI int t_listen(int fd, int b) { int r = g_listen(fd, b); TR("net listen(%d, %d) = %d e%d", fd, b, r, te(r)); return r; }
static GAPI int t_accept(int fd, void* a, unsigned* l) { int r = g_accept(fd, a, l); TR("net accept(%d) = %d e%d %s", fd, r, te(r), r >= 0 && l ? astr(a, *l).c_str() : ""); return r; }
static GAPI int t_getsockname(int fd, void* a, unsigned* l) { int r = g_getsockname(fd, a, l); TR("net getsockname(%d) = %d e%d %s", fd, r, te(r), r ? "" : astr(a, *l).c_str()); return r; }
static GAPI int t_getpeername(int fd, void* a, unsigned* l) { int r = g_getpeername(fd, a, l); TR("net getpeername(%d) = %d e%d %s", fd, r, te(r), r ? "" : astr(a, *l).c_str()); return r; }
static GAPI int64_t t_sendto(int fd, const void* b, size_t n, int f, const void* a, unsigned l) { int64_t r = g_sendto(fd, b, n, f, a, l); TR("net sendto(%d, %zu, 0x%x, %s) = %lld e%d", fd, n, f, a ? astr(a, l).c_str() : "-", (long long)r, te(r)); return r; }
static GAPI int64_t t_send(int fd, const void* b, size_t n, int f) { int64_t r = g_send(fd, b, n, f); TR("net send(%d, %zu, 0x%x) = %lld e%d", fd, n, f, (long long)r, te(r)); return r; }
static GAPI int64_t t_recvfrom(int fd, void* b, size_t n, int f, void* a, unsigned* l) { int64_t r = g_recvfrom(fd, b, n, f, a, l); TR("net recvfrom(%d, %zu, 0x%x) = %lld e%d %s", fd, n, f, (long long)r, te(r), r >= 0 && a ? astr(a, *l).c_str() : ""); return r; }
static GAPI int64_t t_recv(int fd, void* b, size_t n, int f) { int64_t r = g_recv(fd, b, n, f); TR("net recv(%d, %zu, 0x%x) = %lld e%d", fd, n, f, (long long)r, te(r)); return r; }
static GAPI int64_t t_recvmsg(int fd, g_msghdr* m, int f) { size_t cl = m->controllen; int64_t r = g_recvmsg(fd, m, f); TR("net recvmsg(%d, iov %zu, ctl %zu, 0x%x) = %lld e%d %s", fd, m->iovlen, cl, f, (long long)r, te(r), r >= 0 && m->name ? astr(m->name, m->namelen).c_str() : ""); return r; }
static GAPI int t_setsockopt(int fd, int lv, int o, const void* v, unsigned l) { int r = g_setsockopt(fd, lv, o, v, l); TR("net setsockopt(%d, %d, %d, %d, len %u) = %d e%d", fd, lv, o, l >= 4 ? *(const int*)v : -1, l, r, te(r)); return r; }
static GAPI int t_getsockopt(int fd, int lv, int o, void* v, unsigned* l) { int r = g_getsockopt(fd, lv, o, v, l); TR("net getsockopt(%d, %d, %d) = %d e%d val %d", fd, lv, o, r, te(r), r ? 0 : *(int*)v); return r; }
static GAPI int t_ioctl(int fd, unsigned long long q, int* a) { int r = g_ioctl(fd, q, a); TR("net ioctl(%d, 0x%llx) = %d e%d val %d", fd, q, r, te(r), a ? *a : 0); return r; }
static GAPI int t_shutdown(int fd, int h) { int r = g_shutdown(fd, h); TR("net shutdown(%d, %d) = %d e%d", fd, h, r, te(r)); return r; }
static GAPI int t_poll(g_pollfd* p, uint64_t n, int t) {
    int r = g_poll(p, n, t);
    if (r) { std::string s; for (uint64_t i = 0; i < n; i++) s += " " + std::to_string(p[i].fd) + ":" + std::to_string(p[i].events) + "/" + std::to_string(p[i].revents); TR("net poll(n %llu, %d) = %d%s", (unsigned long long)n, t, r, s.c_str()); }
    return r;
}
static GAPI int t_poll_chk(g_pollfd* p, uint64_t n, int t, size_t) { return t_poll(p, n, t); }
static GAPI int t_select(int n, uint64_t* rs, uint64_t* ws, uint64_t* es, g_timeval* tv) { int r = g_select(n, rs, ws, es, tv); if (r) TR("net select(%d) = %d", n, r); return r; }
static GAPI int t_epoll_create(int s) { int r = g_epoll_create(s); TR("net epoll_create = %d", r); return r; }
static GAPI int t_epoll_ctl(int ep, int op, int fd, const g_epoll_event* ev) { int r = g_epoll_ctl(ep, op, fd, ev); TR("net epoll_ctl(%d, op %d, fd %d, ev 0x%x) = %d e%d", ep, op, fd, ev ? ev->events : 0, r, te(r)); return r; }
static GAPI int t_epoll_wait(int ep, g_epoll_event* out, int max, int t) {
    int r = g_epoll_wait(ep, out, max, t);
    if (r) { std::string s; for (int i = 0; i < r; i++) { char b[48]; snprintf(b, sizeof b, " %llx:%x", (unsigned long long)out[i].data, out[i].events); s += b; } TR("net epoll_wait(%d, %d) = %d%s", ep, t, r, s.c_str()); }
    return r;
}
static GAPI int t_epoll_pwait(int ep, g_epoll_event* out, int max, int t, const void*) { return t_epoll_wait(ep, out, max, t); }
static GAPI int t_getaddrinfo(const char* n, const char* s, const g_addrinfo* h, g_addrinfo** res) {
    int r = g_getaddrinfo(n, s, h, res);
    std::string o; for (g_addrinfo* a = r ? nullptr : *res; a; a = a->next) o += " " + astr(a->addr, a->addrlen);
    TR("net getaddrinfo(%s, %s) = %d%s", n ? n : "NULL", s ? s : "NULL", r, o.c_str());
    return r;
}
static GAPI int t_getifaddrs(g_ifaddrs** out) {
    int r = g_getifaddrs(out);
    for (g_ifaddrs* a = r ? nullptr : *out; a; a = a->next) TR("net getifaddrs: %s flags 0x%x %s mask %s", a->name, a->flags, astr(a->addr, 28).c_str(), astr(a->netmask, 28).c_str());
    return r;
}
#undef TR

void shim_net_symbols(SymbolMap& m) {
    WSADATA wsa;
    int e = WSAStartup(MAKEWORD(2, 2), &wsa);
    lumen_log("Winsock %s (%d)", e ? "failed" : "ready", e);
    if (getenv("LUMEN_NET_SELFTEST")) selftest();
    bool tr = g_trace = getenv("LUMEN_NET_TRACE") != nullptr;
#define R(n, f) m[#n] = tr ? (void*)(t_##f) : (void*)(g_##f)
    R(socket, socket); R(connect, connect); R(bind, bind); R(listen, listen); R(accept, accept); R(shutdown, shutdown);
    R(getsockname, getsockname); R(getpeername, getpeername); R(send, send); R(sendto, sendto); R(recv, recv);
    R(recvfrom, recvfrom); R(recvmsg, recvmsg); R(setsockopt, setsockopt); R(getsockopt, getsockopt);
    R(ioctl, ioctl); R(poll, poll); R(__poll_chk, poll_chk); R(select, select);
    R(epoll_create, epoll_create); R(epoll_create1, epoll_create); R(epoll_ctl, epoll_ctl); R(epoll_wait, epoll_wait); R(epoll_pwait, epoll_pwait);
    R(getaddrinfo, getaddrinfo); R(getifaddrs, getifaddrs);
#undef R
#define R(n, f) m[#n] = (void*)(f)
    R(__cmsg_nxthdr, g_cmsg_nxthdr); R(sendmmsg, g_sendmmsg); R(recvmmsg, g_recvmmsg);
    R(__FD_SET_chk, g_fd_set_chk); R(__FD_CLR_chk, g_fd_clr_chk); R(__FD_ISSET_chk, g_fd_isset_chk);
    R(freeaddrinfo, g_freeaddrinfo); R(gai_strerror, g_gai_strerror); R(getnameinfo, g_getnameinfo);
    R(gethostbyname, g_gethostbyname); R(inet_ntop, g_inet_ntop); R(inet_pton, g_inet_pton); R(inet_ntoa, g_inet_ntoa);
    R(if_indextoname, g_if_indextoname); R(freeifaddrs, g_freeifaddrs);
#undef R
}
