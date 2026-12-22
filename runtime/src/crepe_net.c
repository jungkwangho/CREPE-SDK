/* CREPE network link: records, the board's side of the authentication and
 * the frame MAC (docs/protocol.md 12).  See crepe_net.h. */
#include "crepe.h"

#if CREPE_ENABLED && CREPE_NET
#include <string.h>
#include "crepe_net.h"

#ifdef CREPE_TX_LOCK
void CREPE_TX_LOCK(void);
void CREPE_TX_UNLOCK(void);
#define TX_LOCK() CREPE_TX_LOCK()
#define TX_UNLOCK() CREPE_TX_UNLOCK()
#else
#define TX_LOCK() ((void)0)
#define TX_UNLOCK() ((void)0)
#endif

/* ---------------- SHA-256 (FIPS 180-4) ---------------- */
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(crepe_sha256_t *c, const uint8_t *p)
{
    uint32_t w[64], a, b, d, e, f, g, h, cc, t1, t2;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3];
    e = c->h[4]; f = c->h[5]; g = c->h[6]; h = c->h[7];
    for (i = 0; i < 64; i++) {
        t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & cc) ^ (b & cc));
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
    crepe_wipe(w, sizeof w); /* the key's pad passes through here */
}

void crepe_wipe(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--)
        *v++ = 0;
}

void crepe_sha256_init(crepe_sha256_t *c)
{
    static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(c->h, iv, sizeof iv);
    c->bits = 0;
    c->n = 0;
}

void crepe_sha256_update(crepe_sha256_t *c, const uint8_t *p, size_t n)
{
    while (n--) {
        c->buf[c->n++] = *p++;
        c->bits += 8;
        if (c->n == 64) {
            sha_block(c, c->buf);
            c->n = 0;
        }
    }
}

void crepe_sha256_final(crepe_sha256_t *c, uint8_t out[32])
{
    uint64_t bits = c->bits;
    int i;
    uint8_t one = 0x80, zero = 0, len[8];
    crepe_sha256_update(c, &one, 1);
    while (c->n != 56)
        crepe_sha256_update(c, &zero, 1);
    for (i = 0; i < 8; i++)
        len[i] = (uint8_t)(bits >> (56 - 8 * i));
    crepe_sha256_update(c, len, 8);
    for (i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(c->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(c->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(c->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)c->h[i];
    }
    crepe_wipe(c, sizeof *c);
}

/* A port can mark the time keyed state is in registers and on the stack
 * (init .. final): a crash report taken then leaves the registers out
 * (crepe_crash_esp32.c, protocol.md 12.1). */
/* may the calling task send() on the network?  (ports/espidf/crepe_net_lwip.c) */
#if defined(ESP_PLATFORM) && !defined(__ZEPHYR__) && !defined(CREPE_PORT_HOST)
#define NET_SENDER_OK() crepe_net_lwip_sender_ok()
#elif defined(CREPE_PORT_ZEPHYR)
int crepe_net_zephyr_sender_ok(void); /* ports/zephyr/crepe_ble_zephyr.c */
#define NET_SENDER_OK() crepe_net_zephyr_sender_ok()
#elif defined(CREPE_PORT_NRF52)
int crepe_net_nrf52_sender_ok(void); /* ports/arduino/crepe_ble_bluefruit.cpp */
#define NET_SENDER_OK() crepe_net_nrf52_sender_ok()
#else
#define NET_SENDER_OK() 1
#endif

#ifdef CREPE_NET_CRYPTO
#define CRYPTO(on) CREPE_NET_CRYPTO(on)
#else
#define CRYPTO(on) ((void)0)
#endif

/* The compression's working values (a..h: a keyed midstate inside an
 * HMAC) are spilled to the stack below the caller and outlive the call: a
 * MEM_READ of the task's stack would find them.  Each HMAC step that runs
 * a block with the key overwrites that much stack after it (TCP review L6).
 * Measured (gcc -Os/-O2/-O0; Xtensa, RISC-V, Cortex-M0+/M4): the dead
 * chain hmac_final -> sha256_final -> sha256_update -> sha_block reaches
 * 400-512 bytes below hmac_final's frame; an interrupt taken inside
 * sha_block saves the registers below that (RISC-V about 140 bytes, more
 * on Xtensa): 768 covers both with some margin, at about 250 bytes of
 * peak stack over the hash itself. */
#ifndef CREPE_NET_BURN
#define CREPE_NET_BURN 768
#endif
#if defined(__GNUC__) || defined(__clang__)
#define NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOINLINE __declspec(noinline)
#else
#define NOINLINE
#endif
static NOINLINE void burn_stack(void)
{
    uint8_t b[CREPE_NET_BURN];
    crepe_wipe(b, sizeof b);
}

void crepe_hmac_init(crepe_hmac_t *h, const uint8_t *key, size_t klen)
{
    uint8_t k[64];
    int i;
    CRYPTO(1);
    memset(k, 0, sizeof k);
    if (klen > 64) {
        crepe_sha256_init(&h->in);
        crepe_sha256_update(&h->in, key, klen);
        crepe_sha256_final(&h->in, k);
    } else {
        memcpy(k, key, klen);
    }
    for (i = 0; i < 64; i++) {
        h->opad[i] = (uint8_t)(k[i] ^ 0x5c);
        k[i] ^= 0x36;
    }
    crepe_sha256_init(&h->in);
    crepe_sha256_update(&h->in, k, 64);
    crepe_wipe(k, sizeof k);
    burn_stack();
}

void crepe_hmac_update(crepe_hmac_t *h, const uint8_t *p, size_t n)
{
    crepe_sha256_update(&h->in, p, n);
    if (n)
        burn_stack();
}

void crepe_hmac_final(crepe_hmac_t *h, uint8_t out[32])
{
    uint8_t inner[32];
    crepe_sha256_final(&h->in, inner);
    crepe_sha256_init(&h->in);
    crepe_sha256_update(&h->in, h->opad, 64);
    crepe_sha256_update(&h->in, inner, 32);
    crepe_sha256_final(&h->in, out);
    crepe_wipe(inner, sizeof inner);
    crepe_wipe(h, sizeof *h);
    burn_stack();
    CRYPTO(0);
}

static int ct_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    while (n--)
        d |= (uint8_t)(*a++ ^ *b++);
    return d == 0;
}

/* ---------------- state ---------------- */
/* Everything secret in one place, for crepe_net_secret_overlaps (12.1):
 * each slot's two session keys. */
static struct {
    uint8_t k_pc[CREPE_NET_SLOTS][32];
    uint8_t k_board[CREPE_NET_SLOTS][32];
} sec;

enum { S_FREE, S_WAIT, S_SESSION };

typedef struct {
    uint8_t state;
    uint8_t heard; /* sent anything yet (a silent one gives way, 12.3) */
    uint8_t doomed; /* to close at the next tick (found while sending, under
                     * the lock): the CLOSE reason, or 0xFF for none */
    uint32_t since; /* crepe_micros() at the CHALLENGE */
    uint8_t nb[16];
    uint32_t ctr_rx, ctr_tx;
    uint16_t rn;
    uint8_t rec[CREPE_NET_REC_MAX];
    /* a verified frame waiting for the runtime */
    uint16_t in_n;
    uint8_t in[CREPE_NET_WIRE_MAX];
} slot_t;

static slot_t slots[CREPE_NET_SLOTS];
/* the session each slot holds: a number given at AUTH_OK, never 0 */
static uint32_t sess_of[CREPE_NET_SLOTS], sess_next;
/* key_id: computed once */
static uint8_t kid[4], kid_ok;

uint8_t crepe_active_link = CREPE_LINK_NONE;
volatile uint8_t crepe_serial_closed;
int8_t crepe_active_slot = -1;
uint8_t crepe_rx_link = CREPE_LINK_SERIAL;
int8_t crepe_rx_slot = -1;
uint8_t crepe_tx_link = CREPE_LINK_SERIAL;
int8_t crepe_tx_slot = -1;

/* the frame being sent (crepe_net_putc .. crepe_net_flush, under TX_LOCK),
 * after the room for its record header: one send per record */
static uint16_t out_n;
static uint8_t out_over;
static uint8_t out[3 + CREPE_NET_WIRE_MAX + 8];

int crepe_net_secret_overlaps(uintptr_t addr, size_t len)
{
    uintptr_t a = (uintptr_t)&sec, b = (uintptr_t)crepe_net_psk;
    uintptr_t end = addr + len;
    if (len == 0)
        return 0;
    if (end < addr) /* wraps: touches everything */
        return 1;
    return (addr < a + sizeof sec && end > a) || (addr < b + 32u && end > b);
}

uint32_t crepe_net_session(int s)
{
    return s >= 0 && s < CREPE_NET_SLOTS && slots[s].state == S_SESSION ? sess_of[s] : 0;
}

static const uint8_t *key_id(void)
{
    if (!kid_ok) {
        crepe_net_key_id(crepe_net_psk, kid);
        kid_ok = 1;
    }
    return kid;
}

void crepe_net_key_id(const uint8_t psk[32], uint8_t out4[4])
{
    crepe_hmac_t h;
    uint8_t d[32];
    crepe_hmac_init(&h, psk, 32);
    crepe_hmac_update(&h, (const uint8_t *)"CREPE key id", 12);
    crepe_hmac_final(&h, d);
    memcpy(out4, d, 4);
    crepe_wipe(d, sizeof d);
}

void crepe_net_frame_mac(const uint8_t key[32], uint32_t ctr, const uint8_t *wire, size_t n, uint8_t out8[8])
{
    crepe_hmac_t h;
    uint8_t c[4], d[32];
    c[0] = (uint8_t)ctr; c[1] = (uint8_t)(ctr >> 8); c[2] = (uint8_t)(ctr >> 16); c[3] = (uint8_t)(ctr >> 24);
    crepe_hmac_init(&h, key, 32);
    crepe_hmac_update(&h, c, 4);
    crepe_hmac_update(&h, wire, n);
    crepe_hmac_final(&h, d);
    memcpy(out8, d, 8);
    crepe_wipe(d, sizeof d);
}

/* the port's send and close for a slot: TCP's sockets, or BLE */
static int port_send(int s, const uint8_t *p, size_t n)
{
#if CREPE_NET_BLE
    if (s == CREPE_NET_BLE_SLOT)
        return crepe_port_ble_send(p, n);
#endif
    return crepe_port_net_send(s, p, n);
}

static void port_close(int s)
{
#if CREPE_NET_BLE
    if (s == CREPE_NET_BLE_SLOT) {
        crepe_port_ble_close();
        return;
    }
#endif
    crepe_port_net_close(s);
}

/* HMAC(PSK, label | T [| flags]) */
static void derive(const char *label, size_t ln, const uint8_t *t, const uint8_t *flags, uint8_t out32[32])
{
    crepe_hmac_t h;
    crepe_hmac_init(&h, crepe_net_psk, 32);
    crepe_hmac_update(&h, (const uint8_t *)label, ln);
    crepe_hmac_update(&h, t, 42);
    if (flags)
        crepe_hmac_update(&h, flags, 1);
    crepe_hmac_final(&h, out32);
}

/* A record on a slot, whole, under the send lock. */
static void send_rec(int s, uint8_t kind, const uint8_t *body, uint16_t n)
{
    uint8_t r[3 + 33];
    uint16_t len = (uint16_t)(n + 1);
    r[0] = (uint8_t)len;
    r[1] = (uint8_t)(len >> 8);
    r[2] = kind;
    memcpy(r + 3, body, n);
    TX_LOCK();
    /* a record that did not go out whole: the stream is broken, the slot is
     * closed at the next tick */
    if (port_send(s, r, (size_t)(3 + n)) < 0 && slots[s].state != S_FREE)
        slots[s].doomed = 0xFF;
    TX_UNLOCK();
}

static void drop(int s)
{
    slot_t *c = &slots[s];
    TX_LOCK();
    if (CREPE_LINK_IS_NET(crepe_active_link) && crepe_active_slot == s) {
        crepe_active_link = CREPE_LINK_NONE; /* unsolicited frames to serial again */
        crepe_active_slot = -1;
    }
    if (CREPE_LINK_IS_NET(crepe_tx_link) && crepe_tx_slot == s) {
        crepe_tx_link = CREPE_LINK_SERIAL;
        crepe_tx_slot = -1;
    }
    crepe_wipe(sec.k_pc[s], 32);
    crepe_wipe(sec.k_board[s], 32);
    memset(c, 0, sizeof *c);
    sess_of[s] = 0;
    TX_UNLOCK();
}

void crepe_net_set_active(uint8_t link, int8_t slot)
{
    TX_LOCK();
    crepe_active_link = link;
    crepe_active_slot = slot;
    TX_UNLOCK();
}

static void close_with(int s, uint8_t reason)
{
    send_rec(s, CREPE_NK_CLOSE, &reason, 1);
    drop(s);
    port_close(s);
}

int crepe_net_accept(void)
{
    int s, use = -1;
    for (s = 0; s < CREPE_NET_TCP_SLOTS; s++)
        if (slots[s].state == S_WAIT) {
            if (slots[s].heard)
                return -1; /* one that is authenticating keeps its turn */
            drop(s);          /* a silent one gives way */
            port_close(s);
        }
    for (s = 0; s < CREPE_NET_TCP_SLOTS && use < 0; s++)
        if (slots[s].state == S_FREE)
            use = s;
    if (use < 0)
        return -1;
    slots[use].state = S_WAIT; /* reserved: crepe_net_open sends the CHALLENGE */
    slots[use].since = crepe_micros();
    return use;
}

void crepe_net_open(int s)
{
    uint8_t ch[21];
    if (s < 0 || s >= CREPE_NET_SLOTS || slots[s].state != S_WAIT)
        return;
    slots[s].since = crepe_micros(); /* the second starts with the CHALLENGE */
    crepe_port_random(slots[s].nb, 16);
    ch[0] = 1; /* ver */
    memcpy(ch + 1, key_id(), 4);
    memcpy(ch + 5, slots[s].nb, 16);
    send_rec(s, CREPE_NK_CHALLENGE, ch, 21);
}

#if CREPE_NET_BLE
void crepe_net_ble_open(void)
{
    int s = CREPE_NET_BLE_SLOT;
    if (slots[s].state != S_FREE)
        drop(s); /* the connection before, if its end was not seen */
    slots[s].state = S_WAIT;
    crepe_net_open(s); /* the CHALLENGE; AUTH within the second, as on TCP */
}
#endif

void crepe_net_tick(void)
{
    uint32_t now = crepe_micros();
    int s;
    if (crepe_serial_closed) {
        crepe_serial_closed = 0;
        if (crepe_active_link == CREPE_LINK_SERIAL)
            crepe_net_set_active(CREPE_LINK_NONE, -1);
    }
    for (s = 0; s < CREPE_NET_SLOTS; s++) {
        uint8_t d = slots[s].doomed;
        if (d == 0xFF) {
            drop(s);
            port_close(s);
        } else if (d) {
            close_with(s, d);
        } else if (slots[s].state == S_WAIT && (uint32_t)(now - slots[s].since) >= CREPE_NET_AUTH_MS * 1000u) {
            close_with(s, CREPE_CLOSE_TIMEOUT);
        }
    }
}

void crepe_net_gone(int s)
{
    if (s >= 0 && s < CREPE_NET_SLOTS)
        drop(s);
}

static uint16_t rec_len_ok(uint8_t kind, uint16_t len, uint8_t state)
{
    if (state == S_WAIT)
        return kind == CREPE_NK_AUTH && len == 33;
    return kind == CREPE_NK_FRAME && len >= 17 && len <= 272;
}

static int on_auth(int s, const uint8_t *b)
{
    slot_t *c = &slots[s];
    uint8_t t[42], mac[32], ok[17];
    int o;
    memcpy(t, "CREPE", 5);
    t[5] = 1;
    memcpy(t + 6, key_id(), 4);
    memcpy(t + 10, c->nb, 16);
    memcpy(t + 26, b, 16); /* nonce_pc */
    derive("PC", 2, t, NULL, mac);
    if (!ct_eq(mac, b + 16, 16)) {
        crepe_wipe(mac, sizeof mac);
        close_with(s, CREPE_CLOSE_AUTH);
        return -1;
    }
    ok[0] = 0;
    for (o = 0; o < CREPE_NET_SLOTS; o++)
        if (o != s && slots[o].state == S_SESSION) {
            close_with(o, CREPE_CLOSE_TAKEN); /* only now, after authentication */
            ok[0] |= CREPE_NET_FLAG_REPLACED;
        }
    if (crepe_active_link == CREPE_LINK_SERIAL)
        ok[0] |= CREPE_NET_FLAG_SERIAL;
    derive("BD", 2, t, ok, mac);
    memcpy(ok + 1, mac, 16);
    TX_LOCK();
    derive("K PC>BD", 7, t, NULL, sec.k_pc[s]);
    derive("K BD>PC", 7, t, NULL, sec.k_board[s]);
    c->state = S_SESSION;
    c->ctr_rx = c->ctr_tx = 0;
    if (++sess_next == 0)
        sess_next = 1;
    sess_of[s] = sess_next;
    TX_UNLOCK();
    crepe_wipe(mac, sizeof mac);
    crepe_wipe(t, sizeof t);
    send_rec(s, CREPE_NK_AUTH_OK, ok, 17);
    return 0;
}

int crepe_net_rx(int s, const uint8_t *p, size_t n)
{
    slot_t *c;
    size_t took = 0;
    if (s < 0 || s >= CREPE_NET_SLOTS || slots[s].state == S_FREE || slots[s].doomed)
        return -1;
    c = &slots[s];
    if (n)
        c->heard = 1;
    while (took < n) {
        uint16_t len;
        /* a verified frame not yet taken: the rest stays with the port */
        if (c->in_n)
            break;
        c->rec[c->rn++] = p[took++];
        if (c->rn < 3)
            continue;
        len = (uint16_t)(c->rec[0] | c->rec[1] << 8);
        if (!rec_len_ok(c->rec[2], len, c->state)) {
            if (c->state == S_WAIT)
                close_with(s, CREPE_CLOSE_AUTH);
            else {
                drop(s);
                port_close(s);
            }
            return -1;
        }
        if (c->rn < 2 + len)
            continue;
        c->rn = 0;
        if (c->state == S_WAIT) {
            if (on_auth(s, c->rec + 3) < 0)
                return -1;
        } else {
            uint8_t mac[8];
            uint16_t w = (uint16_t)(len - 9);
            if (c->ctr_rx > 0xFFFFFFFEu) {
                close_with(s, CREPE_CLOSE_COUNTER);
                return -1;
            }
            crepe_net_frame_mac(sec.k_pc[s], c->ctr_rx, c->rec + 3, w, mac);
            if (!ct_eq(mac, c->rec + 3 + w, 8)) {
                close_with(s, CREPE_CLOSE_MAC);
                return -1;
            }
            c->ctr_rx++;
            memcpy(c->in, c->rec + 3, w);
            c->in_n = w;
        }
    }
    return (int)took;
}

const uint8_t *crepe_net_frame(int *s, size_t *n)
{
    int i;
    for (i = 0; i < CREPE_NET_SLOTS; i++)
        if (slots[i].state == S_SESSION && slots[i].in_n) {
            *s = i;
            *n = slots[i].in_n;
            return slots[i].in;
        }
    return NULL;
}

void crepe_net_frame_done(int s) { slots[s].in_n = 0; }

void crepe_net_putc(uint8_t b)
{
    if (out_n < CREPE_NET_WIRE_MAX)
        out[3 + out_n++] = b;
    else
        out_over = 1;
}

void crepe_net_flush(void)
{
    int s = crepe_tx_slot;
    uint16_t len;
    slot_t *c;
    if (s < 0 || s >= CREPE_NET_SLOTS || slots[s].state != S_SESSION || out_over || out_n < 8) {
        out_n = 0;
        out_over = 0;
        return; /* text outside frames, or no session: nothing goes out unauthenticated */
    }
    c = &slots[s];
    if (c->doomed) {
        out_n = 0;
        return;
    }
    if (!NET_SENDER_OK()) {
        /* a task that must not send() (lwIP's own thread would wait for
         * itself): the frame is dropped before its counter is taken, so
         * the PC sees no gap (re-review L1/L2) */
        out_n = 0;
        return;
    }
    if (c->ctr_tx > 0xFFFFFFFEu) {
        out_n = 0;
        c->doomed = CREPE_CLOSE_COUNTER; /* the lock is held: closed at the tick */
        return;
    }
    /* the counter is taken and the MAC made here, under the send lock the
     * frame was written in (12.4) */
    crepe_net_frame_mac(sec.k_board[s], c->ctr_tx++, out + 3, out_n, out + 3 + out_n);
    len = (uint16_t)(1 + out_n + 8);
    out[0] = (uint8_t)len;
    out[1] = (uint8_t)(len >> 8);
    out[2] = CREPE_NK_FRAME;
    if (port_send(s, out, (size_t)(3 + out_n + 8)) < 0) {
        out_n = 0;
        c->doomed = 0xFF;
        return;
    }
    out_n = 0;
}

#endif /* CREPE_ENABLED && CREPE_NET */
