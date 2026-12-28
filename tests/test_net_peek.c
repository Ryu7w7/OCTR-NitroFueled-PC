/* Deterministic receive + epoll check, without a network or real sockets.
 * cc -std=gnu11 -O2 -ffunction-sections -Wl,--gc-sections -pthread -Isrc \
 *   tests/test_net_peek.c src/runtime_net_{bridge,tunnel,eos,ping}.c -o test_net_peek
 * On MinGW also pass -flto -fwhole-program -lws2_32. */
#include "runtime_net.h"
#include <assert.h>
#include <string.h>
#include <stdlib.h>

static struct sockaddr_in source;
static uint8_t packet[4096];
static int packet_len, reads, wanted_wait, native_ready;
static int fake_select(int n, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv) {
    (void)n;
    assert(tv && tv->tv_sec == wanted_wait / 1000000 && tv->tv_usec == wanted_wait % 1000000);
    if (native_ready) assert(FD_ISSET((SOCKET)native_ready, r));
    FD_ZERO(r);
    FD_ZERO(w);
    FD_ZERO(e);
    if (native_ready) FD_SET((SOCKET)native_ready, r);
    return native_ready != 0;
}
static int fake_recvfrom(SOCKET s, char *buf, int cap, int flags, struct sockaddr *from, NativeSockLen *len) {
    (void)s;
    assert(!(flags & MSG_PEEK) && packet_len >= 0 && cap >= packet_len && *len >= sizeof(source));
    memcpy(from, &source, sizeof(source));
    *len = sizeof(source);
    memcpy(buf, packet, (size_t)packet_len);
    ++reads;
    const int n = packet_len;
    packet_len = -1;
    return n;
}
#define recvfrom fake_recvfrom
#define recv(...) (assert(0 && "unexpected native recv"), -1)
#define select fake_select
#define sendto(s, buf, n, flags, addr, len) (n)
#include "../src/runtime_net.c"

void runtime_public_itemless_reset(void) { assert(0); }
int runtime_ai_catchup_discovery(void) { return 0; }
int runtime_ai_catchup_receive(const char *peer, const uint8_t *p, size_t n, uint64_t now) {
    (void)peer; (void)p; (void)n; (void)now;
    return 0;
}
int runtime_elimination_net_receive(const char *peer, const uint8_t *p, size_t n, uint64_t now) {
    (void)peer; (void)p; (void)n; (void)now;
    return 0;
}
#ifdef _WIN32
#define put(k,v) assert(_putenv_s(k,v) == 0)
#else
#define put(k,v) assert(setenv(k,v,1) == 0)
#endif

int main(void) {
    put("BB_ONLINE", "1");
    put("BB_ONLINE_SERVER", "127.0.0.1");
    put("BB_ONLINE_TUNNEL", "1");
    put("BB_ONLINE_NAT_PORT", "3074");
    put("BB_ONLINE_DIRECT", "1");
    put("BB_ONLINE_BRIDGE", "");
    put("BB_ONLINE_EOS", "");
    put("BB_NET_LAG_MS", "0");
    const int first = vsocket_alloc(11, 0, "first");
    const int second = vsocket_alloc(12, 0, "second");
    const int tcp = vsocket_alloc(13, 1, "tcp");
    vsocket_get(first)->tunnel = vsocket_get(second)->tunnel = 1;
    const int ep = runtime_net_epoll_create("peek", 0);
    OrbisNetEpollEvent reg = {.events = ORBIS_NET_EPOLLIN, .ident = 123, .data.u64 = 456}, events[3];
    assert(!runtime_net_epoll_control(ep, ORBIS_NET_EPOLL_CTL_ADD, first, &reg));
    reg.ident = 0;
    assert(!runtime_net_epoll_control(ep, ORBIS_NET_EPOLL_CTL_ADD, second, &reg));
    assert(!runtime_net_epoll_control(ep, ORBIS_NET_EPOLL_CTL_ADD, tcp, &reg));
    uint8_t dst[4096];
    OrbisNetSockaddrIn addr;
    uint32_t addrlen = sizeof(addr);
    const uint32_t peer = htonl(0xc0000201u);
    source = addr_of(htonl(INADDR_LOOPBACK), 3074);
    packet_len = (int)tun_wrap(packet, sizeof(packet), 0, peer, 3099, "first", 5);
    assert(runtime_net_recvfrom(first, dst, 1, 2, NULL, NULL) == 1 && dst[0] == 'f');
    assert(runtime_net_epoll_wait(ep, events, 3, -1) == 1);
    assert(events[0].events == ORBIS_NET_EPOLLIN && events[0].ident == 123 && events[0].data.u64 == 456);
    assert(runtime_net_recvfrom(first, dst, 8, 2, (OrbisNetSockaddr *)&addr, &addrlen) == 5);
    assert(!memcmp(dst,"first",5) && addrlen == sizeof(addr) && addr.sin_addr.s_addr == peer &&
           addr.sin_port == htons(3099) && reads == 1);
    native_ready = 13;
    assert(runtime_net_epoll_wait(ep, events, 3, 1000000) == 2 && events[1].ident == (uint64_t)tcp);
    native_ready = 0;
    reg.events = ORBIS_NET_EPOLLOUT;
    assert(!runtime_net_epoll_control(ep, ORBIS_NET_EPOLL_CTL_MOD, first, &reg));
    wanted_wait = 27000;
    assert(runtime_net_epoll_wait(ep, events, 3, wanted_wait) == 0);
    wanted_wait = 0;
    reg.events = ORBIS_NET_EPOLLIN;
    assert(!runtime_net_epoll_control(ep, ORBIS_NET_EPOLL_CTL_MOD, first, &reg));

    source = addr_of(peer, 3099);
    packet_len = 2048 + TUN_HEADER_LEN;
    memset(packet, 0x55, (size_t)packet_len);
    assert(runtime_net_recvfrom(second, dst, 1, 2, NULL, NULL) == 1);
    assert(runtime_net_epoll_wait(ep, events, 3, -1) == 2);
    assert(runtime_net_recv(first, dst, sizeof(dst), 0) == 5 && !memcmp(dst, "first", 5));
    assert(runtime_net_epoll_wait(ep, events, 3, -1) == 1 && events[0].ident == (uint64_t)second);
    assert(runtime_net_recvfrom(second, dst, sizeof(dst), 0, NULL, NULL) == 2048 + TUN_HEADER_LEN);
    assert(!memcmp(dst, packet, 2048 + TUN_HEADER_LEN) && reads == 2);
    wanted_wait = 23000;
    assert(runtime_net_epoll_wait(ep, events, 3, wanted_wait) == 0);

    packet_len = 0;
    assert(runtime_net_recvfrom(first, dst, 1, 2, NULL, NULL) == 0);
    wanted_wait = 0;
    assert(runtime_net_epoll_wait(ep, events, 3, -1) == 1);
    assert(runtime_net_recvfrom(first, dst, 1, 0, NULL, NULL) == 0 && reads == 3);
    packet_len = 7;
    assert(runtime_net_recvfrom(first, dst, 1, 2, NULL, NULL) == 1);
    vsocket_free(first);
    assert(vsocket_alloc(11, 0, "new host") == first);
    vsocket_get(first)->tunnel = 1;
    wanted_wait = 5000;
    assert(runtime_net_epoll_wait(ep, events, 3, wanted_wait) == 0);
    packet_len = 3;
    memcpy(packet, "new", 3);
    assert(runtime_net_recvfrom(first, dst, sizeof(dst), 0, NULL, NULL) == 3);
    assert(!memcmp(dst, "new", 3) && reads == 5);
    puts("PASS: tunnel peek readiness, full datagrams, socket isolation and host reuse");
    return 0;
}
