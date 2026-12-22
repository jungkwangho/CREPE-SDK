/* crepe_net_zephyr.c - the network link over TCP (docs/protocol.md 12) on
 * Zephyr's own network stack (CONFIG_NET_TCP, CONFIG_NET_SOCKETS): a listener
 * and up to CREPE_NET_TCP_SLOTS connections, read without waiting by
 * crepe_poll() (crepe_port_net_poll), as ports/espidf/crepe_net_lwip.c does.
 * The board's name, the random numbers, who may send and the restart are in
 * crepe_ble_zephyr.c, shared with BLE.
 *
 * crepe_start_tcp() may be called before the network is up: the listener takes
 * whatever address the board gets.  Joining Wi-Fi is the program's work
 * (the CREPE extension adds crepe_links.c for it).
 *
 * mDNS (CREPE_TCP_MDNS): Zephyr's responder (CONFIG_MDNS_RESPONDER,
 * CONFIG_DNS_SD, CONFIG_NET_HOSTNAME_ENABLE) with the service and TXT of
 * ports/espidf/crepe_mdns.c.  The host name becomes crepe-xxxx when it may be
 * set (CONFIG_NET_HOSTNAME_DYNAMIC) and the program left Zephyr's default.
 * The responder has one place for services added at run time
 * (mdns_responder_set_ext_records): CREPE takes it; the program's own go in
 * with DNS_SD_REGISTER_SERVICE.
 */
#include "crepe.h"

#if defined(CREPE_PORT_ZEPHYR) && CREPE_ENABLED && CREPE_NET_TCP
#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/net/socket.h>
#include "crepe_net.h"
#include "crepe_rpc.h"

#ifndef CREPE_NET_SEND_MS
#define CREPE_NET_SEND_MS 300 /* a peer that stops reading: the record is given up (crepe_net.h) */
#endif
#ifndef CREPE_NET_KEEPALIVE_S
#define CREPE_NET_KEEPALIVE_S 5 /* a PC gone without closing: about idle + 3 x 2 s */
#endif
BUILD_ASSERT(CREPE_NET_TCP_SLOTS == 2, "ns[] below starts two slots closed");

/* set by crepe_start_tcp once it listens; the crepe thread reads it */
static volatile int lsock = -1;
static int ns[CREPE_NET_TCP_SLOTS] = {-1, -1};
static uint8_t nbuf[CREPE_NET_TCP_SLOTS][512]; /* read, not yet taken */
static int nn[CREPE_NET_TCP_SLOTS];

int crepe_port_net_send(int s, const uint8_t *p, size_t n)
{
    int64_t until = k_uptime_get() + CREPE_NET_SEND_MS;
    size_t off = 0;
    if (s < 0 || s >= CREPE_NET_TCP_SLOTS || ns[s] < 0)
        return -1;
    while (off < n) {
        /* never a waiting send(): without CONFIG_NET_CONTEXT_SNDTIMEO it
         * has no end.  No room (the window, the buffers): tried again */
        ssize_t k = zsock_send(ns[s], p + off, n - off, ZSOCK_MSG_DONTWAIT);
        if (k > 0) {
            off += (size_t)k;
            continue;
        }
        if (k < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != ENOBUFS && errno != ENOMEM)
            return -1;
        if (k_uptime_get() >= until)
            return -1;
        k_msleep(2);
    }
    return 0;
}

void crepe_port_net_close(int s)
{
    if (s < 0 || s >= CREPE_NET_TCP_SLOTS)
        return;
    if (ns[s] >= 0) {
        zsock_close(ns[s]); /* what was sent still goes out */
        ns[s] = -1;
    }
    nn[s] = 0;
}

static void take_connection(void)
{
    int one = 1, s, c = zsock_accept(lsock, NULL, NULL);
    if (c < 0)
        return;
    (void)zsock_setsockopt(c, NET_IPPROTO_TCP, ZSOCK_TCP_NODELAY, &one, sizeof one);
#if defined(CONFIG_NET_TCP_KEEPALIVE)
    {
        int idle = CREPE_NET_KEEPALIVE_S, intvl = 2, cnt = 3;
        (void)zsock_setsockopt(c, ZSOCK_SOL_SOCKET, ZSOCK_SO_KEEPALIVE, &one, sizeof one);
        (void)zsock_setsockopt(c, NET_IPPROTO_TCP, ZSOCK_TCP_KEEPIDLE, &idle, sizeof idle);
        (void)zsock_setsockopt(c, NET_IPPROTO_TCP, ZSOCK_TCP_KEEPINTVL, &intvl, sizeof intvl);
        (void)zsock_setsockopt(c, NET_IPPROTO_TCP, ZSOCK_TCP_KEEPCNT, &cnt, sizeof cnt);
    }
#endif
    s = crepe_net_accept();
    if (s < 0) {
        zsock_close(c); /* another is authenticating: refused */
        return;
    }
    ns[s] = c; /* the slot's socket, then its CHALLENGE */
    nn[s] = 0;
    crepe_net_open(s);
}

/* from crepe_port_net_poll (crepe_ble_zephyr.c) */
void crepe_zephyr_tcp_poll(void)
{
    int s;
    if (lsock >= 0)
        take_connection();
    for (s = 0; s < CREPE_NET_TCP_SLOTS; s++) {
        int took;
        if (ns[s] < 0)
            continue;
        if (nn[s] < (int)sizeof nbuf[s]) {
            ssize_t k = zsock_recv(ns[s], nbuf[s] + nn[s], sizeof nbuf[s] - (size_t)nn[s], ZSOCK_MSG_DONTWAIT);
            if (k == 0 || (k < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                crepe_net_gone(s); /* the peer closed, or the network went */
                crepe_port_net_close(s);
                continue;
            }
            if (k > 0)
                nn[s] += (int)k;
        }
        if (!nn[s])
            continue;
        took = crepe_net_rx(s, nbuf[s], (size_t)nn[s]);
        if (took < 0) {
            crepe_port_net_close(s); /* closed already if it sent a CLOSE */
            continue;
        }
        memmove(nbuf[s], nbuf[s] + took, (size_t)(nn[s] - took));
        nn[s] -= took;
    }
}

/* a connection is open: the crepe thread then looks more often */
int crepe_zephyr_tcp_open(void)
{
    int s;
    for (s = 0; s < CREPE_NET_TCP_SLOTS; s++)
        if (ns[s] >= 0)
            return 1;
    return 0;
}

/* before a restart: the connections ended, so the PC sees it at once.  By
 * close, which sends what is left and then the FIN: Zephyr has no
 * shutdown(SHUT_WR) (ENOTSUP) */
void crepe_zephyr_tcp_end(void)
{
    int s;
    for (s = 0; s < CREPE_NET_TCP_SLOTS; s++)
        crepe_port_net_close(s);
}

/* ---- mDNS ---------------------------------------------------------------- */
#if defined(CONFIG_MDNS_RESPONDER_DNS_SD)
#include <zephyr/net/dns_sd.h>
#include <zephyr/net/hostname.h>
#include <zephyr/net/mdns_responder.h>

/* the chip's last four hex digits, or 0 (crepe_ble_zephyr.c) */
int crepe_zephyr_chip4(char out[5]);

static char *hex_item(char *o, const char *key, const uint8_t *b, int n)
{
    static const char h[] = "0123456789abcdef";
    size_t k = strlen(key);
    int i;
    *o++ = (char)(k + 2 * (size_t)n); /* a TXT string: its length, then key=value */
    memcpy(o, key, k);
    o += k;
    for (i = 0; i < n; i++) {
        *o++ = h[b[i] >> 4];
        *o++ = h[b[i] & 15];
    }
    return o;
}

int crepe_mdns_start(uint16_t port)
{
    /* the responder keeps the pointers */
    static char txt[40];
    static uint16_t be_port;
    static struct dns_sd_rec rec;
    uint32_t hash = CREPE_ROM_U32(&RPC_MANIFEST_HASH);
    uint8_t hb[4] = {(uint8_t)(hash >> 24), (uint8_t)(hash >> 16), (uint8_t)(hash >> 8), (uint8_t)hash};
    uint8_t kid[4];
    char *o = txt;
    int rc;
    crepe_net_key_id(crepe_net_psk, kid);
    o = hex_item(o, "k=", kid, 4);
    memcpy(o, "\x03v=1", 4);
    o += 4;
    o = hex_item(o, "m=", hb, 4);
    be_port = net_htons(port);
    rec.instance = crepe_name();
    rec.service = "_crepe";
    rec.proto = "_tcp";
    rec.domain = "local";
    rec.text = txt;
    rec.text_size = (size_t)(o - txt);
    rec.port = &be_port;
#if defined(CONFIG_NET_HOSTNAME_DYNAMIC)
    if (strcmp(net_hostname_get(), "zephyr") == 0) {
        char host[] = "crepe-xxxx";
        if (crepe_zephyr_chip4(host + 6))
            (void)net_hostname_set(host, strlen(host));
    }
#endif
    rc = mdns_responder_set_ext_records(&rec, 1);
    if (rc) {
        crepe_logf("crepe: mDNS service not added (%d)", rc);
        return -1;
    }
    crepe_logf("crepe: on mDNS as %s (_crepe._tcp)", crepe_name());
    return 0;
}
#else
int crepe_mdns_start(uint16_t port)
{
    (void)port;
    crepe_logf("crepe: CREPE_TCP_MDNS needs CONFIG_MDNS_RESPONDER=y, CONFIG_DNS_SD=y and CONFIG_NET_HOSTNAME_ENABLE=y");
    return -1;
}
#endif

int crepe_start_tcp(uint16_t port, uint8_t flags)
{
    struct net_sockaddr_in a = {0};
    int one = 1, l;
    if (lsock >= 0)
        return 0;
    l = zsock_socket(NET_AF_INET, NET_SOCK_STREAM, NET_IPPROTO_TCP);
    if (l < 0) {
        crepe_logf("crepe: no socket for the network link (%d)", errno);
        return -1;
    }
    (void)zsock_setsockopt(l, ZSOCK_SOL_SOCKET, ZSOCK_SO_REUSEADDR, &one, sizeof one);
    a.sin_family = NET_AF_INET;
    a.sin_addr.s_addr = net_htonl(NET_INADDR_ANY);
    a.sin_port = net_htons(port);
    /* accept() never waits */
    if (zsock_fcntl(l, ZVFS_F_SETFL, ZVFS_O_NONBLOCK) < 0 ||
        zsock_bind(l, (struct net_sockaddr *)&a, sizeof a) != 0 || zsock_listen(l, 2) != 0) {
        crepe_logf("crepe: port %u could not be opened (%d)", (unsigned)port, errno);
        zsock_close(l);
        return -1;
    }
    lsock = l; /* last: the crepe thread now accepts on it */
    crepe_logf("crepe: network link on port %u", (unsigned)port);
    if (flags & CREPE_TCP_MDNS)
        crepe_mdns_start(port); /* the link works without a name */
    return 0;
}
#endif
