/* CREPE network link (docs/protocol.md 12): the records that wrap frames on
 * TCP, the board's side of the authentication, and the frame MAC.
 *
 * A port with a network link (CREPE_NET=1) gives the four functions at the
 * end and calls crepe_net_accept / crepe_net_rx / crepe_net_tick / the
 * close notice from its own task; the runtime routes frames between the
 * serial link and the network session (crepe_frame.c, crepe_core.c).
 *
 * The key: `crepe_net_psk`, 32 bytes, from the project's key file (the
 * build writes it; protocol.md 12.1).  The firmware file holds it. */
#ifndef CREPE_NET_H
#define CREPE_NET_H
#include <stddef.h>
#include <stdint.h>
#include "crepe_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- SHA-256 and HMAC-SHA256 (portable C; small, not fast) ---- */
typedef struct {
    uint32_t h[8];
    uint64_t bits;
    uint8_t buf[64];
    uint8_t n;
} crepe_sha256_t;

void crepe_sha256_init(crepe_sha256_t *c);
void crepe_sha256_update(crepe_sha256_t *c, const uint8_t *p, size_t n);
void crepe_sha256_final(crepe_sha256_t *c, uint8_t out[32]);

typedef struct {
    crepe_sha256_t in;
    uint8_t opad[64];
} crepe_hmac_t;

void crepe_hmac_init(crepe_hmac_t *h, const uint8_t *key, size_t klen);
void crepe_hmac_update(crepe_hmac_t *h, const uint8_t *p, size_t n);
void crepe_hmac_final(crepe_hmac_t *h, uint8_t out[32]); /* wipes h */
/* Wipes memory the compiler must not skip. */
void crepe_wipe(void *p, size_t n);

/* ---- records (12.2) ---- */
#define CREPE_NK_CHALLENGE 0x01
#define CREPE_NK_AUTH 0x02
#define CREPE_NK_AUTH_OK 0x03
#define CREPE_NK_FRAME 0x04
#define CREPE_NK_CLOSE 0x05

#define CREPE_CLOSE_TAKEN 1
#define CREPE_CLOSE_AUTH 2
#define CREPE_CLOSE_MAC 3
#define CREPE_CLOSE_TIMEOUT 4
#define CREPE_CLOSE_COUNTER 5

#define CREPE_NET_FLAG_REPLACED 0x01
#define CREPE_NET_FLAG_SERIAL 0x02

/* the longest wire frame (frame_max 255: 0x00 + COBS(259) + 0x00) */
#define CREPE_NET_WIRE_MAX 263
#define CREPE_NET_REC_MAX (2 + 272)

/* Link ids: the E_LINK detail and HELLO's take (12.5). */
#define CREPE_LINK_NONE 0
#define CREPE_LINK_SERIAL 1
#define CREPE_LINK_TCP 2
#define CREPE_LINK_BLE 3
/* a network link: the session is on one of crepe_net's slots */
#define CREPE_LINK_IS_NET(l) ((l) >= CREPE_LINK_TCP)

/* TCP: two connections at most, the session and one waiting to
 * authenticate.  BLE (CREPE_NET_BLE): one connection, the slot after them.
 * A session on either takes the other's (12.5). */
#define CREPE_NET_TCP_SLOTS 2
#if CREPE_NET_BLE
#define CREPE_NET_BLE_SLOT CREPE_NET_TCP_SLOTS
#define CREPE_NET_SLOTS (CREPE_NET_TCP_SLOTS + 1)
#define CREPE_NET_LINK_OF(s) ((s) == CREPE_NET_BLE_SLOT ? CREPE_LINK_BLE : CREPE_LINK_TCP)
#else
#define CREPE_NET_SLOTS CREPE_NET_TCP_SLOTS
#define CREPE_NET_LINK_OF(s) CREPE_LINK_TCP
#endif
/* AUTH must come within this (12.3) */
#define CREPE_NET_AUTH_MS 1000u

extern const uint8_t crepe_net_psk[32];

/* key_id, T and the derived values of 12.3, for the tests */
void crepe_net_key_id(const uint8_t psk[32], uint8_t out[4]);
/* the board on mDNS (ports/espidf/crepe_mdns.c): 0, or -1 */
int crepe_mdns_start(uint16_t port);
void crepe_net_frame_mac(const uint8_t key[32], uint32_t ctr, const uint8_t *wire, size_t n, uint8_t out[8]);

/* ---- for the port ---- */
/* A TCP connection came: the slot it gets, or -1: close it at once (another is
 * authenticating and has spoken).  A waiting connection that has sent
 * nothing is closed to make room (12.3 step 2; crepe_port_net_close on its
 * slot, which may be the one returned).  The port ties the socket to the
 * slot, then calls crepe_net_open, which sends the CHALLENGE on it. */
int crepe_net_accept(void);
void crepe_net_open(int slot);
/* Bytes from the slot's socket.  Returns how many it took (fewer than n
 * while a verified frame waits for crepe_poll: the port keeps the rest and
 * offers it again), or -1 when the port must close the socket (the CLOSE
 * record, if any, was sent already). */
int crepe_net_rx(int slot, const uint8_t *p, size_t n);
/* Time passes (crepe_micros()): a waiting connection whose second ran out
 * is closed, and so is one a send failed on.  Each crepe_poll calls it. */
void crepe_net_tick(void);
/* The port's socket went away (peer closed, error). */
void crepe_net_gone(int slot);

/* Does [addr, addr+len) touch the key or the session keys?  MEM_READ,
 * MEM_WRITE and SAMPLE refuse it on every link (12.1). */
int crepe_net_secret_overlaps(uintptr_t addr, size_t len);

/* The session a slot holds now (a number given at AUTH_OK, never 0), or 0:
 * a call's late answer goes only to the session it came from. */
uint32_t crepe_net_session(int slot);

/* the port gives these */
void crepe_port_net_poll(void); /* from crepe_poll: accept and read the sockets */
/* RESET (protocol.md 12.5): restart the board.  The RET was handed to the
 * link just before: let it reach the PC first (drain the UART, close the
 * sockets gracefully and wait a moment) or the PC sees a lost link instead
 * of the answer. */
void crepe_port_restart(void);
/* One whole record (called under TX_LOCK: every task that sends waits).  It
 * must return within a bounded time - a send timeout of a few hundred ms -
 * and say <0 when the record did not go: the slot is then closed at the
 * next tick.  A peer that stops reading must never hold the board. */
int crepe_port_net_send(int slot, const uint8_t *p, size_t n);
void crepe_port_net_close(int slot);
void crepe_port_random(uint8_t *p, size_t n); /* hardware RNG */
#if CREPE_NET_BLE
/* BLE (12.6), from the port's poll (the crepe task): the PC turned on
 * notifications - authentication starts on the BLE slot (a CHALLENGE);
 * what it writes goes to crepe_net_rx(CREPE_NET_BLE_SLOT, ...); its going
 * to crepe_net_gone(CREPE_NET_BLE_SLOT). */
void crepe_net_ble_open(void);
/* the port gives these, like crepe_port_net_send / _close for the slot */
int crepe_port_ble_send(const uint8_t *p, size_t n);
void crepe_port_ble_close(void);
void crepe_port_ble_poll(void);
/* a central has CREPE's notifications on (its records may be sent) */
int crepe_port_ble_linked(void);
int crepe_port_ble_open(void); /* a PC is connected */
#endif
#if defined(ESP_PLATFORM)
/* ports/espidf/crepe_net_lwip.c: any connection open; and what the port
 * gives it (its serial output out, before a RESET restarts the board) */
int crepe_net_lwip_open(void);
/* the poller or the call worker: the tasks that may send() on a socket
 * (crepe_net_flush drops another's frame, a backstop for crepe_txq.c) */
int crepe_net_lwip_sender_ok(void);
void crepe_port_net_drain(void);
#endif

/* ---- for the runtime (crepe_frame.c / crepe_core.c) ---- */
extern uint8_t crepe_active_link; /* CREPE_LINK_*: the session's link */
extern int8_t crepe_active_slot;  /* its slot when it is a network link */
extern uint8_t crepe_rx_link;     /* the link of the request being handled */
extern int8_t crepe_rx_slot;
extern uint8_t crepe_tx_link; /* where frames go now */
extern int8_t crepe_tx_slot;
/* the session's link changes (HELLO): both values under TX_LOCK, as other
 * tasks read them to send */
void crepe_net_set_active(uint8_t link, int8_t slot);
/* set by a port that sees the PC close the serial port (USB CDC: DTR going
 * off), from any context: the next crepe_poll() ends a serial session, so
 * a network link needs no take afterwards (protocol.md 12.5) */
extern volatile uint8_t crepe_serial_closed;
/* collect one outgoing frame for the TX slot; flush sends it as a FRAME */
void crepe_net_putc(uint8_t b);
void crepe_net_flush(void);
/* The next verified frame waiting on a slot: its wire bytes, or NULL. */
const uint8_t *crepe_net_frame(int *slot, size_t *n);
void crepe_net_frame_done(int slot);

#ifdef __cplusplus
}
#endif
#endif
