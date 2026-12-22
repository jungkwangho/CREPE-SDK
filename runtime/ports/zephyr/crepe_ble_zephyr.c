/* crepe_ble_zephyr.c - the network link over BLE (docs/protocol.md 12.6) on
 * Zephyr's Bluetooth host: the GATT service of the ESP-IDF ports (RX written
 * by the PC, TX notified to it) carrying the same records.  crepe_net.c does
 * the authentication on its BLE slot; this file moves the bytes, and gives
 * crepe_net.c what a network port gives besides the TCP slots, which are
 * crepe_net_zephyr.c's (empty without CREPE_NET_TCP).
 *
 * The service is defined at build time (BT_GATT_SERVICE_DEFINE): a program
 * running Bluetooth itself has it already and advertises the board itself;
 * crepe_start_ble(name) turns Bluetooth on if the program has not and
 * advertises (one connection at a time).
 *
 * Threads: Bluetooth's threads call the GATT and connection callbacks; they
 * only note what happened and keep what was written, then wake the crepe
 * thread, which takes it (crepe_port_ble_poll, from crepe_poll) and does the
 * rest.  Notifications are sent by the crepe thread or the call thread; the
 * other threads' frames wait in the send queue while a PC is connected
 * (crepe_net_zephyr_may_send), since a notification waits for a buffer that
 * Bluetooth's own threads free.
 */
#include "crepe.h"

#if defined(CREPE_PORT_ZEPHYR) && CREPE_ENABLED && CREPE_NET
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/reboot.h>
#if defined(CONFIG_HWINFO)
#include <zephyr/drivers/hwinfo.h>
#endif
#include "crepe_net.h"

/* the crepe thread (crepe_port_zephyr.c): wake it, and is this it */
void crepe_port_zephyr_wake(void);
int crepe_port_zephyr_is_poller(void);

/* The board's name on the network (BLE advertising): CREPE-xxxx, the last
 * two bytes of the chip's ID (on an ESP32 its MAC, as the ESP-IDF port
 * names it), unless the program names it. */
static char board_name[32];

void crepe_set_name(const char *name)
{
    size_t n = name ? strlen(name) : 0;
    if (n >= sizeof board_name)
        n = sizeof board_name - 1;
    memcpy(board_name, name ? name : "", n);
    board_name[n] = 0;
}

/* the chip ID's last two bytes in hex; 0 (and "") without an ID */
int crepe_zephyr_chip4(char out[5])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t id[16] = {0};
    int n = 0; /* ssize_t needs headers a build without Bluetooth lacks */
#if defined(CONFIG_HWINFO)
    n = hwinfo_get_device_id(id, sizeof id);
#endif
    out[0] = 0;
    if (n < 2)
        return 0;
    out[0] = hex[id[n - 2] >> 4];
    out[1] = hex[id[n - 2] & 15];
    out[2] = hex[id[n - 1] >> 4];
    out[3] = hex[id[n - 1] & 15];
    out[4] = 0;
    return 1;
}

const char *crepe_name(void)
{
    if (!board_name[0]) {
        memcpy(board_name, "CREPE-", 6);
        if (!crepe_zephyr_chip4(board_name + 6))
            board_name[5] = 0; /* no ID to tell boards apart */
    }
    return board_name;
}

void crepe_port_random(uint8_t *p, size_t n)
{
#if defined(CONFIG_CSPRNG_ENABLED)
    if (sys_csrand_get(p, n) == 0)
        return;
#endif
    sys_rand_get(p, n);
}

#if CREPE_NET_TCP
void crepe_zephyr_tcp_poll(void); /* crepe_net_zephyr.c */
int crepe_zephyr_tcp_open(void);
void crepe_zephyr_tcp_end(void);
#else
/* no TCP sockets in this build: those slots never open */
int crepe_port_net_send(int slot, const uint8_t *p, size_t n)
{
    (void)slot;
    (void)p;
    (void)n;
    return -1;
}
void crepe_port_net_close(int slot) { (void)slot; }
#endif

void crepe_port_net_poll(void)
{
#if CREPE_NET_TCP
    crepe_zephyr_tcp_poll();
#endif
#if CREPE_NET_BLE
    crepe_port_ble_poll();
#endif
}

/* how long the crepe thread may sleep, in ms: a socket does not wake it (BLE
 * and the UART do) */
int crepe_net_zephyr_wait_ms(void)
{
#if CREPE_NET_TCP
    if (crepe_zephyr_tcp_open())
        return 1;
#endif
    return 10;
}

/* may this thread send a frame now (crepe_txq.c), and the last word under
 * the TX lock (crepe_net.c): while a PC is connected over BLE or the session
 * is on TCP, only the crepe thread and the call thread (the network's own
 * threads would wait for themselves) */
int crepe_net_zephyr_sender_ok(void)
{
#if CREPE_CALL_TASK
    if (crepe_port_in_call_task())
        return 1;
#endif
    return crepe_port_zephyr_is_poller();
}

uint8_t crepe_net_zephyr_may_send(void)
{
#if CREPE_NET_BLE
    if (crepe_port_ble_linked())
        return (uint8_t)crepe_net_zephyr_sender_ok();
#endif
    return !CREPE_LINK_IS_NET(crepe_active_link) || crepe_net_zephyr_sender_ok();
}

#if CREPE_NET_BLE
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/hci.h>

#ifndef CREPE_NET_SEND_MS
#define CREPE_NET_SEND_MS 300 /* the record is given up (crepe_net.h) */
#endif
#ifndef CREPE_BLE_RX
#define CREPE_BLE_RX 1024 /* written, not yet taken by the crepe thread */
#endif
#ifndef CREPE_BLE_IDLE_MS
#define CREPE_BLE_IDLE_MS 5000 /* a connection with CREPE's notifications off is ended */
#endif
#ifndef CREPE_BLE_CLOSE_MS
#define CREPE_BLE_CLOSE_MS 1000 /* after a CLOSE record the PC disconnects; else the board does */
#endif
#ifndef CREPE_BLE_INFLIGHT
/* notifications handed to Bluetooth, not yet sent: a notification from a
 * thread of the program waits for a buffer for ever (Zephyr's ATT), so
 * CREPE keeps its own count below the pool and gives up after
 * CREPE_NET_SEND_MS instead */
#define CREPE_BLE_INFLIGHT 2
#endif

/* 6484a5c7-9703-4ef8-9404-d1bee4395abd (service), ...c8 (RX), ...c9 (TX) */
#define CREPE_UUID(b) BT_UUID_128_ENCODE(0x6484a5c7 + (b), 0x9703, 0x4ef8, 0x9404, 0xd1bee4395abdULL)
static const struct bt_uuid_128 svc_uuid = BT_UUID_INIT_128(CREPE_UUID(0));
static const struct bt_uuid_128 rx_uuid = BT_UUID_INIT_128(CREPE_UUID(1));
static const struct bt_uuid_128 tx_uuid = BT_UUID_INIT_128(CREPE_UUID(2));

static struct k_spinlock lock;
/* under lock: the PC that turned on TX notifications (the one connection
 * CREPE serves) and the one connection (subscribed or not), each with a
 * reference held */
static struct bt_conn *conn;
static struct bt_conn *peer;
static uint32_t peer_t0; /* since when peer has had CREPE's notifications off */
/* bumped at every subscription: a send for the session before goes nowhere,
 * even when a new connection is the same object (NimBLE port, review L1) */
static uint32_t gen;
static uint8_t ev_open, ev_gone, over;
static uint8_t rbuf[CREPE_BLE_RX];
static uint16_t rn;
/* notifications of subscription `gen` not yet sent: a connection that ends
 * does not call back for its queued ones (Zephyr ATT drops them), so the
 * count starts again with every subscription (review M1) */
static atomic_t inflight;
static uint8_t own_stack;

/* the crepe thread's */
static uint32_t sess_gen;
static struct bt_conn *closing; /* a CLOSE was sent on it at closing_t0 (a reference) */
static uint32_t closing_t0, closing_gen;
static uint8_t pbuf[512];
static int pn;

/* a reference to conn (or peer), or NULL; with the generation */
static struct bt_conn *take(struct bt_conn **which, uint32_t *g)
{
    struct bt_conn *c;
    k_spinlock_key_t k = k_spin_lock(&lock);
    c = *which ? bt_conn_ref(*which) : NULL;
    if (g)
        *g = gen;
    k_spin_unlock(&lock, k);
    return c;
}

/* ---- Bluetooth's threads ---- */
static ssize_t rx_write(struct bt_conn *c, const struct bt_gatt_attr *attr, const void *buf, uint16_t len,
                        uint16_t offset, uint8_t flags)
{
    (void)attr;
    (void)flags;
    if (offset)
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
    k_spinlock_key_t k = k_spin_lock(&lock);
    if (c != conn) {
        k_spin_unlock(&lock, k);
        return BT_GATT_ERR(BT_ATT_ERR_WRITE_NOT_PERMITTED); /* not the PC being served */
    }
    if (rn + len <= sizeof rbuf) {
        memcpy(rbuf + rn, buf, len);
        rn = (uint16_t)(rn + len);
    } else {
        over = 1; /* the PC writes faster than the board reads: the stream is broken */
    }
    k_spin_unlock(&lock, k);
    crepe_port_zephyr_wake();
    return len;
}

/* the subscription ends (notifications off, or the connection goes): the
 * reference to let go of once the lock is released, or NULL */
static struct bt_conn *ended_locked(struct bt_conn *c)
{
    struct bt_conn *was = conn;
    if (c == peer)
        peer_t0 = crepe_micros(); /* still connected, or about to go */
    if (!conn || c != conn)
        return NULL;
    conn = NULL;
    gen++; /* callbacks still to come are the old subscription's */
    atomic_set(&inflight, 0);
    ev_open = 0; /* a session not yet begun is not begun at all */
    rn = 0;
    ev_gone = 1;
    return was;
}

static ssize_t ccc_write(struct bt_conn *c, const struct bt_gatt_attr *attr, uint16_t value)
{
    struct bt_conn *drop = NULL;
    (void)attr;
    k_spinlock_key_t k = k_spin_lock(&lock);
    if (value & BT_GATT_CCC_NOTIFY) {
        if (conn && conn != c) {
            k_spin_unlock(&lock, k);
            return sizeof(value); /* one PC at a time: the first keeps it */
        }
        if (!conn)
            conn = bt_conn_ref(c);
        gen++;
        atomic_set(&inflight, 0);
        rn = 0;
        ev_open = 1;
    } else {
        drop = ended_locked(c);
    }
    k_spin_unlock(&lock, k);
    if (drop)
        bt_conn_unref(drop);
    crepe_port_zephyr_wake();
    return sizeof(value);
}

static void ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    (void)attr;
    (void)value;
}

BT_GATT_SERVICE_DEFINE(crepe_svc, BT_GATT_PRIMARY_SERVICE(&svc_uuid.uuid),
                       BT_GATT_CHARACTERISTIC(&rx_uuid.uuid, BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
                                              BT_GATT_PERM_WRITE, NULL, rx_write, NULL),
                       BT_GATT_CHARACTERISTIC(&tx_uuid.uuid, BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL, NULL, NULL),
                       BT_GATT_CCC_WITH_WRITE_CB(ccc_changed, ccc_write, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE));
#define TX_ATTR (&crepe_svc.attrs[4]) /* the TX value */

static void advertise(void);
static void adv_work_fn(struct k_work *w)
{
    (void)w;
    advertise();
}
static K_WORK_DEFINE(adv_work, adv_work_fn);

static void connected(struct bt_conn *c, uint8_t err)
{
    struct bt_conn_info info;
    if (err)
        return; /* recycled() advertises again */
    if (bt_conn_get_info(c, &info) != 0 || info.role != BT_CONN_ROLE_PERIPHERAL)
        return; /* the program's own link as a central (review L7) */
    k_spinlock_key_t k = k_spin_lock(&lock);
    if (!peer) {
        peer = bt_conn_ref(c);
        peer_t0 = crepe_micros();
    }
    k_spin_unlock(&lock, k);
}

static void disconnected(struct bt_conn *c, uint8_t reason)
{
    struct bt_conn *drop, *was_peer = NULL;
    (void)reason;
    k_spinlock_key_t k = k_spin_lock(&lock);
    drop = ended_locked(c);
    if (peer == c) {
        was_peer = peer;
        peer = NULL;
    }
    k_spin_unlock(&lock, k);
    if (drop)
        bt_conn_unref(drop);
    if (was_peer)
        bt_conn_unref(was_peer);
    crepe_port_zephyr_wake();
}

/* a connection's object is free again: advertising may start (Zephyr's
 * advice, rather than at the disconnect) */
static void recycled(void)
{
    if (own_stack)
        k_work_submit(&adv_work);
}

BT_CONN_CB_DEFINE(crepe_conn_cb) = {
    .connected = connected,
    .disconnected = disconnected,
    .recycled = recycled,
};

static void advertise(void)
{
    const struct bt_data ad[] = {
        BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR),
        BT_DATA_BYTES(BT_DATA_UUID128_ALL, CREPE_UUID(0)), /* the PC lists CREPE boards only */
    };
    const char *name = crepe_name();
    size_t ln = strlen(name);
    /* the name in the scan response (31 bytes do not hold both): 29 at
     * most, a longer one goes shortened */
    struct bt_data sd = {
        .type = ln > 29 ? BT_DATA_NAME_SHORTENED : BT_DATA_NAME_COMPLETE,
        .data_len = (uint8_t)(ln > 29 ? 29 : ln),
        .data = (const uint8_t *)name,
    };
    if (peer)
        return; /* one connection at a time: again when it goes */
    int rc = bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, ad, ARRAY_SIZE(ad), &sd, 1);
    if (rc && rc != -EALREADY)
        printk("crepe: BLE advertising did not start (%d)\n", rc);
}

/* ---- the crepe thread's side (crepe_net.h) ---- */
int crepe_port_ble_linked(void) { return conn != NULL; }
int crepe_port_ble_open(void) { return conn != NULL && closing == NULL; }

static void sent(struct bt_conn *c, void *user)
{
    (void)c;
    k_spinlock_key_t k = k_spin_lock(&lock);
    if ((uint32_t)(uintptr_t)user == gen && atomic_get(&inflight) > 0)
        atomic_dec(&inflight);
    k_spin_unlock(&lock, k);
}

int crepe_port_ble_send(const uint8_t *p, size_t n)
{
    uint32_t g, t0 = crepe_micros();
    struct bt_conn *c = take(&conn, &g);
    int rc = 0;
    if (!c)
        return -1;
    if (g != sess_gen) {
        bt_conn_unref(c);
        return -1;
    }
    uint16_t mtu = bt_gatt_get_mtu(c), chunk = mtu > 23 ? (uint16_t)(mtu - 3) : 20;
    while (n) {
        uint16_t k = n < chunk ? (uint16_t)n : chunk;
        if (atomic_get(&inflight) >= CREPE_BLE_INFLIGHT) {
            if ((uint32_t)(crepe_micros() - t0) >= CREPE_NET_SEND_MS * 1000u) {
                rc = -1;
                break;
            }
            k_msleep(1); /* Bluetooth's buffers are in use: wait a moment */
            continue;
        }
        struct bt_gatt_notify_params np = {.attr = TX_ATTR, .data = p, .len = k, .func = sent, .user_data = (void *)(uintptr_t)g};
        {
            /* counted for this subscription only: one that began meanwhile
             * is not this send's (review L1) */
            k_spinlock_key_t kk = k_spin_lock(&lock);
            int same = g == gen;
            if (same)
                atomic_inc(&inflight);
            k_spin_unlock(&lock, kk);
            if (!same) {
                rc = -1;
                break;
            }
        }
        if (bt_gatt_notify_cb(c, &np) != 0) {
            k_spinlock_key_t kk = k_spin_lock(&lock);
            if (g == gen && atomic_get(&inflight) > 0)
                atomic_dec(&inflight);
            k_spin_unlock(&lock, kk);
            rc = -1;
            break;
        }
        p += k;
        n -= k;
    }
    bt_conn_unref(c);
    return rc;
}

/* A disconnect does not wait for queued notifications: the CLOSE record
 * just sent would be lost.  The PC disconnects when it reads it; the board
 * does after CREPE_BLE_CLOSE_MS if it has not (timers()). */
void crepe_port_ble_close(void)
{
    struct bt_conn *c = take(&conn, NULL);
    if (!c)
        return;
    if (closing == c) {
        bt_conn_unref(c);
        return;
    }
    if (closing)
        bt_conn_unref(closing);
    closing = c;
    closing_gen = sess_gen;
    closing_t0 = crepe_micros();
}

static void timers(void)
{
    uint32_t g, p_t0;
    struct bt_conn *c = take(&conn, &g);
    struct bt_conn *p;
    k_spinlock_key_t k = k_spin_lock(&lock);
    p = peer ? bt_conn_ref(peer) : NULL;
    p_t0 = peer_t0; /* before the time below: a peer_t0 later than now would look 71 minutes old */
    k_spin_unlock(&lock, k);
    uint32_t now = crepe_micros();
    if (closing) {
        if (closing != c || closing_gen != g) {
            bt_conn_unref(closing); /* it ended */
            closing = NULL;
        } else if ((uint32_t)(now - closing_t0) >= CREPE_BLE_CLOSE_MS * 1000u) {
            bt_conn_disconnect(closing, BT_HCI_ERR_REMOTE_USER_TERM_CONN); /* its end comes as a callback */
            closing_t0 = now;
        }
    }
    /* a central that connected but is not (or no longer) the PC being
     * served holds CREPE's one connection: advertising has stopped */
    if (own_stack && p && p != c && (uint32_t)(now - p_t0) >= CREPE_BLE_IDLE_MS * 1000u) {
        k = k_spin_lock(&lock);
        peer_t0 = now;
        k_spin_unlock(&lock, k);
        bt_conn_disconnect(p, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
    }
    if (p)
        bt_conn_unref(p);
    if (c)
        bt_conn_unref(c);
}

void crepe_port_ble_poll(void)
{
    uint8_t open, gone, broken;
    uint32_t g = 0;
    int took;
    timers();
    k_spinlock_key_t k = k_spin_lock(&lock);
    open = ev_open;
    gone = ev_gone;
    broken = over;
    ev_open = ev_gone = over = 0;
    if (open)
        g = gen; /* sess_gen moves only once the session before is dropped */
    if (!broken && rn && pn < (int)sizeof pbuf) {
        uint16_t n = (uint16_t)(sizeof pbuf - (size_t)pn);
        if (n > rn)
            n = rn;
        memcpy(pbuf + pn, rbuf, n);
        memmove(rbuf, rbuf + n, (size_t)(rn - n));
        rn = (uint16_t)(rn - n);
        pn += n;
    }
    k_spin_unlock(&lock, k);
    if (gone || broken) {
        crepe_net_gone(CREPE_NET_BLE_SLOT);
        pn = 0;
        if (broken)
            crepe_port_ble_close();
    }
    if (open) {
        pn = 0;
        if (closing) {
            bt_conn_unref(closing);
            closing = NULL;
        }
        crepe_net_gone(CREPE_NET_BLE_SLOT); /* the session before, if any */
        sess_gen = g;
        crepe_net_ble_open(); /* the CHALLENGE */
    }
    if (closing)
        pn = 0; /* what a closed session's PC still writes */
    if (!pn)
        return;
    took = crepe_net_rx(CREPE_NET_BLE_SLOT, pbuf, (size_t)pn);
    if (took < 0) {
        pn = 0;
        crepe_port_ble_close(); /* CLOSE sent already, if there was one */
        return;
    }
    memmove(pbuf, pbuf + took, (size_t)(pn - took));
    pn -= took;
}

/* the service is there from the build: nothing to register */
int crepe_ble_register(void) { return 0; }
int crepe_ble_gap_event(void *event)
{
    (void)event;
    return 0;
}

int crepe_start_ble(const char *name)
{
    if (own_stack)
        return 0;
    if (name)
        crepe_set_name(name);
    if (!bt_is_ready()) {
        int rc = bt_enable(NULL);
        if (rc && rc != -EALREADY) {
            crepe_logf("crepe: BLE did not start (bt_enable %d)", rc);
            return -1;
        }
    }
    own_stack = 1;
    advertise();
    crepe_logf("crepe: BLE link as %s", crepe_name());
    return 0;
}
#endif /* CREPE_NET_BLE */

/* RESET (crepe_net.h): the RET is on its way; let it out, end the
 * connection, then restart */
void crepe_port_restart(void)
{
#if CREPE_NET_TCP
    crepe_zephyr_tcp_end();
#endif
    k_msleep(100);
#if CREPE_NET_BLE
    {
        struct bt_conn *c = take(&peer, NULL);
        if (c) {
            bt_conn_disconnect(c, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
            bt_conn_unref(c);
            k_msleep(50);
        }
    }
#endif
    sys_reboot(SYS_REBOOT_COLD);
}
#endif
