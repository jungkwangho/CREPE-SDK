/* crepe_net_lwip.c - the network link's sockets (docs/protocol.md 12) for
 * the ports on ESP-IDF's lwIP: the ESP-IDF port and the Arduino-ESP32 port
 * (Arduino-ESP32 is built on ESP-IDF).  A listener and up to
 * CREPE_NET_TCP_SLOTS connections, all non-blocking to read; crepe_poll() reads
 * them (crepe_port_net_poll).  The port gives crepe_port_net_drain(): its
 * serial output out before a RESET restarts the board.
 */
#if defined(ESP_PLATFORM) && !defined(CREPE_PORT_HOST) && !defined(__ZEPHYR__)
#include "crepe.h"

#if CREPE_ENABLED && CREPE_NET
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include "crepe_net.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#ifndef CREPE_NET_SEND_MS
#define CREPE_NET_SEND_MS 300 /* a peer that stops reading: the record is given up (crepe_net.h) */
#endif
#ifndef CREPE_NET_KEEPALIVE_S
/* a PC gone without closing (lid shut, Wi-Fi roamed): the connection, and
 * the session with it, ends after about idle + 3 x 2 s (review L2) */
#define CREPE_NET_KEEPALIVE_S 5
#endif
_Static_assert(CREPE_NET_TCP_SLOTS == 2, "ns[] below starts two slots closed");
/* the TCP slots are crepe_net's first ones; BLE's (CREPE_NET_BLE) comes after
 * them and is not this file's: crepe_net.c hands it to the BLE port */
/* the listener: set by crepe_start_tcp (the application's task) only once
 * it listens without blocking - the crepe task reads it (review L1) */
static volatile int lsock = -1;
static int ns[CREPE_NET_TCP_SLOTS] = {-1, -1};     /* each slot's socket */
/* the task that polls (crepe_poll): it sends to the network itself */
static volatile TaskHandle_t poller;
static uint8_t nbuf[CREPE_NET_TCP_SLOTS][512];     /* read, not yet taken */
static int nn[CREPE_NET_TCP_SLOTS];

int crepe_port_net_send(int s, const uint8_t *p, size_t n)
{
    size_t off = 0;
    if (s < 0 || s >= CREPE_NET_TCP_SLOTS || ns[s] < 0)
        return -1;
    while (off < n) {
        /* blocking with SO_SNDTIMEO: bounded, never for ever */
        int k = send(ns[s], p + off, n - off, 0);
        if (k <= 0)
            return -1;
        off += (size_t)k;
    }
    return 0;
}

void crepe_port_net_close(int s)
{
    if (s >= 0 && s < CREPE_NET_TCP_SLOTS && ns[s] >= 0) {
        shutdown(ns[s], SHUT_RDWR);
        close(ns[s]);
        ns[s] = -1;
    }
    if (s >= 0 && s < CREPE_NET_TCP_SLOTS)
        nn[s] = 0;
}

void crepe_port_random(uint8_t *p, size_t n) { esp_fill_random(p, n); }

/* The board's name on the network (BLE advertising, mDNS): CREPE-xxxx, the
 * last two bytes of the chip's base MAC, unless the program names it. */
static char board_name[32];

void crepe_set_name(const char *name)
{
    size_t n = name ? strlen(name) : 0;
    if (n >= sizeof board_name)
        n = sizeof board_name - 1;
    memcpy(board_name, name ? name : "", n);
    board_name[n] = 0;
}

const char *crepe_name(void)
{
    if (!board_name[0]) {
        uint8_t mac[6] = {0};
        static const char hex[] = "0123456789abcdef";
        esp_efuse_mac_get_default(mac);
        memcpy(board_name, "CREPE-", 6);
        board_name[6] = hex[mac[4] >> 4];
        board_name[7] = hex[mac[4] & 15];
        board_name[8] = hex[mac[5] >> 4];
        board_name[9] = hex[mac[5] & 15];
        board_name[10] = 0;
    }
    return board_name;
}

void crepe_port_net_poll(void)
{
    int s;
    poller = xTaskGetCurrentTaskHandle();
    if (lsock >= 0) {
        int c = accept(lsock, NULL, NULL);
        if (c >= 0) {
            int one = 1;
            struct timeval tv = {CREPE_NET_SEND_MS / 1000, (CREPE_NET_SEND_MS % 1000) * 1000};
            setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
#if defined(TCP_KEEPIDLE) && defined(TCP_KEEPINTVL) && defined(TCP_KEEPCNT)
            {
                int idle = CREPE_NET_KEEPALIVE_S, intvl = 2, cnt = 3;
                setsockopt(c, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
                setsockopt(c, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof intvl);
                setsockopt(c, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof cnt);
            }
#endif
            s = crepe_net_accept();
            if (s < 0) {
                close(c); /* another is authenticating: refused */
            } else {
                ns[s] = c; /* the slot's socket, then its CHALLENGE */
                nn[s] = 0;
                crepe_net_open(s);
            }
        }
    }
    for (s = 0; s < CREPE_NET_TCP_SLOTS; s++) {
        int k, took;
        if (ns[s] < 0)
            continue;
        if (nn[s] < (int)sizeof nbuf[s]) {
            k = recv(ns[s], nbuf[s] + nn[s], sizeof nbuf[s] - (size_t)nn[s], MSG_DONTWAIT);
            if (k == 0 || (k < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                crepe_net_gone(s); /* the peer closed, or the network went */
                crepe_port_net_close(s);
                continue;
            }
            if (k > 0)
                nn[s] += k;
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
#if CREPE_NET_BLE
    crepe_port_ble_poll();
#endif
}

/* any connection open: the crepe task then looks at the sockets more often */
int crepe_net_lwip_open(void)
{
    int s;
    for (s = 0; s < CREPE_NET_TCP_SLOTS; s++)
        if (ns[s] >= 0)
            return 1;
#if CREPE_NET_BLE
    return crepe_port_ble_open();
#else
    return 0;
#endif
}

/* crepe_txq.c: may this task send a frame now?  While the session is on
 * the network, only the poller and the call worker: lwIP's own thread would
 * wait for itself in send() (with TX_LOCK held), the Wi-Fi task would wait
 * for a peer that stopped reading.  The others' frames are queued and the
 * poller sends them (review M1). */
uint8_t crepe_net_lwip_may_send(void)
{
#if CREPE_NET_BLE
    /* While a BLE central is connected, its records (CHALLENGE, AUTH_OK,
     * CLOSE) go out under TX_LOCK and take NimBLE's host lock inside it.  A
     * task that holds the host lock (NimBLE logging under it, a program's
     * ble_gap_* call) and then waited for TX_LOCK would stop both for good:
     * other tasks queue their frames then, even when the session is on
     * serial (BLE re-review M2). */
    if (crepe_port_ble_linked())
        return (uint8_t)crepe_net_lwip_sender_ok();
#endif
    return !CREPE_LINK_IS_NET(crepe_active_link) || crepe_net_lwip_sender_ok();
}

/* The final word, under TX_LOCK when the record is made (crepe_net_flush):
 * the link may have changed to the network after crepe_txq.c asked above
 * (re-review L1), and without the send queue (CREPE_TXQ=0) nothing asks
 * there at all (re-review L2).  Another task's frame is then dropped. */
int crepe_net_lwip_sender_ok(void)
{
#if CREPE_CALL_TASK
    if (crepe_port_in_call_task())
        return 1;
#endif
    return xTaskGetCurrentTaskHandle() == poller;
}

/* RESET: the RET is on its way; let it out, end the connections gracefully,
 * then restart (crepe_net.h) */
void crepe_port_restart(void)
{
    int s;
    crepe_port_net_drain();
    for (s = 0; s < CREPE_NET_TCP_SLOTS; s++)
        if (ns[s] >= 0)
            shutdown(ns[s], SHUT_WR);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

int crepe_start_tcp(uint16_t port, uint8_t flags)
{
    struct sockaddr_in a;
    int one = 1, l;
    if (lsock >= 0)
        return 0;
    l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (l < 0)
        return -1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    fcntl(l, F_SETFL, fcntl(l, F_GETFL, 0) | O_NONBLOCK); /* accept() never waits */
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(l, (struct sockaddr *)&a, sizeof a) != 0 || listen(l, 2) != 0) {
        close(l);
        return -1;
    }
    lsock = l; /* last: the crepe task now accepts on it */
    crepe_logf("crepe: network link on port %u", (unsigned)port);
    if (flags & CREPE_TCP_MDNS)
        crepe_mdns_start(port); /* the link works without a name */
    return 0;
}
#endif
#endif
