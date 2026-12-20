/* crepe_ble_nimble.c - the network link over BLE (docs/protocol.md 12.6) on
 * ESP-IDF's NimBLE: a GATT service of its own (RX written by the PC, TX
 * notified to it) that carries the same records as TCP.  crepe_net.c does
 * the authentication on its BLE slot; this file moves the bytes.
 *
 * Two ways to start it:
 *   crepe_start_ble(name)   CREPE starts NimBLE, advertises and takes one
 *                           connection at a time (the usual way);
 *   crepe_ble_register()    the program runs NimBLE itself: call it with its
 *                           own services, before the host starts, and pass
 *                           every GAP event of its connections to
 *                           crepe_ble_gap_event().
 *
 * Arduino-ESP32: the same code, on the chips whose Arduino build has NimBLE
 * (ESP32-C3, S3, C6, H2; the classic ESP32's has Bluedroid:
 * crepe_ble_bluedroid.c).  Turned on with
 * -DCREPE_NET_BLE=1 in build_flags: NimBLE is always in Arduino's sdkconfig,
 * and linking this file into every program with a key would add NimBLE and
 * keep the BLE controller's memory that Arduino otherwise frees at start.
 *
 * Threads: NimBLE's host task calls the GAP and GATT callbacks; they only
 * note what happened and keep what was written.  The crepe task takes it
 * (crepe_port_ble_poll, from crepe_poll) and does the rest.  Notifications
 * are sent by the crepe task or the call worker, under TX_LOCK
 * (crepe_port_ble_send) - never by the host task: the send may wait for
 * buffers that only the host task frees.
 */
#if defined(ESP_PLATFORM) && !defined(CREPE_PORT_HOST) && !defined(__ZEPHYR__)
#include "crepe.h"

#if CREPE_ENABLED && CREPE_NET && CREPE_NET_BLE
#include "sdkconfig.h"
#if !defined(CONFIG_BT_NIMBLE_ENABLED) && !defined(CONFIG_BT_BLUEDROID_ENABLED)
#error "CREPE_NET_BLE needs Bluetooth: NimBLE or Bluedroid (ESP-IDF: CONFIG_BT_ENABLED and one of them in sdkconfig)"
#endif
/* Bluedroid (the classic ESP32 under Arduino): crepe_ble_bluedroid.c */
#if defined(CONFIG_BT_NIMBLE_ENABLED)
#if defined(ARDUINO)
/* Arduino frees the BLE controller's memory before setup() unless a BLE
 * library is linked: this header's constructor says one is */
#if defined(__has_include) && !__has_include("esp32-hal-alloc-ble-mem.h")
#error "CREPE_NET_BLE on Arduino-ESP32 needs a newer core (one with esp32-hal-alloc-ble-mem.h): update the espressif32 platform"
#endif
#include "esp32-hal-alloc-ble-mem.h"
#endif
#include <string.h>
#include "crepe_net.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#ifndef CREPE_NET_SEND_MS
#define CREPE_NET_SEND_MS 300 /* the record is given up (crepe_net.h) */
#endif
#ifndef CREPE_BLE_RX
#define CREPE_BLE_RX 1024 /* written, not yet taken by the crepe task */
#endif
#ifndef CREPE_BLE_IDLE_MS
#define CREPE_BLE_IDLE_MS 5000 /* a connection with CREPE's notifications off is ended */
#endif
#ifndef CREPE_BLE_CLOSE_MS
#define CREPE_BLE_CLOSE_MS 1000 /* after a CLOSE record the PC disconnects; else the board does */
#endif

/* 6484a5c7-9703-4ef8-9404-d1bee4395abd (service), ...c8 (RX), ...c9 (TX):
 * NimBLE wants the bytes little-endian */
#define CREPE_UUID(b) \
    BLE_UUID128_INIT(0xbd, 0x5a, 0x39, 0xe4, 0xbe, 0xd1, 0x04, 0x94, 0xf8, 0x4e, 0x03, 0x97, b, 0xa5, 0x84, 0x64)
static const ble_uuid128_t svc_uuid = CREPE_UUID(0xc7);
static const ble_uuid128_t rx_uuid = CREPE_UUID(0xc8);
static const ble_uuid128_t tx_uuid = CREPE_UUID(0xc9);

static uint16_t tx_handle;
/* the PC that turned on TX notifications: the one connection CREPE serves */
static volatile uint16_t conn = BLE_HS_CONN_HANDLE_NONE;
static uint8_t own_stack, own_addr;
/* bumped at every subscription: a send for the session before goes nowhere,
 * even when a new connection got the same handle (review L1) */
static volatile uint32_t gen;
static uint32_t sess_gen; /* the crepe task's: the subscription its slot serves */
/* own stack: the one connection, subscribed or not, and since when it has
 * had CREPE's notifications off (review M1) */
static volatile uint16_t peer = BLE_HS_CONN_HANDLE_NONE;
static volatile uint32_t peer_t0;
/* the crepe task's: since when nothing is connected and nothing advertised */
static uint32_t silent_t0;
static uint8_t silent;
/* the host task's: the connection an extended advertisement ended with
 * (ADV_COMPLETE reason 0), known to the host before its CONNECT event */
static volatile uint16_t adv_conn = BLE_HS_CONN_HANDLE_NONE;
#ifndef CREPE_BLE_READV_MS
#define CREPE_BLE_READV_MS 15000
#endif
/* the crepe task's: a CLOSE was sent on this connection at closing_t0 (M2) */
static uint16_t closing = BLE_HS_CONN_HANDLE_NONE;
static uint32_t closing_t0, closing_gen; /* the subscription it closed: handles are reused */

/* from the host task to the crepe task, under mux */
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t ev_open, ev_gone, over;
static uint8_t rbuf[CREPE_BLE_RX];
static uint16_t rn;
/* the crepe task's: bytes taken, not yet accepted by crepe_net_rx */
static uint8_t pbuf[512];
static int pn;

static int gap_event(struct ble_gap_event *e, void *arg);
static void advertise(void);
static int adv_on(void)
{
#if MYNEWT_VAL(BLE_EXT_ADV)
    return ble_gap_ext_adv_active(0);
#else
    return ble_gap_adv_active();
#endif
}

static int access(uint16_t ch, uint16_t ah, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)ah;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
        return BLE_ATT_ERR_UNLIKELY;
    if (ch != conn)
        return BLE_ATT_ERR_WRITE_NOT_PERMITTED; /* not the PC being served */
    {
        uint16_t n = OS_MBUF_PKTLEN(ctxt->om);
        portENTER_CRITICAL(&mux);
        if (rn + n <= sizeof rbuf) {
            os_mbuf_copydata(ctxt->om, 0, n, rbuf + rn);
            rn = (uint16_t)(rn + n);
        } else {
            over = 1; /* the PC writes faster than the board reads: the stream is broken */
        }
        portEXIT_CRITICAL(&mux);
    }
    return 0;
}

static const struct ble_gatt_svc_def svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &svc_uuid.u,
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {.uuid = &rx_uuid.u, .access_cb = access, .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP},
                {.uuid = &tx_uuid.u, .access_cb = access, .flags = BLE_GATT_CHR_F_NOTIFY, .val_handle = &tx_handle},
                {0},
            },
    },
    {0},
};

int crepe_ble_register(void)
{
    int rc = ble_gatts_count_cfg(svcs);
    if (rc == 0)
        rc = ble_gatts_add_svcs(svcs);
    return rc == 0 ? 0 : -1;
}

/* ---- the crepe task's side (crepe_net.h) ---- */
int crepe_port_ble_linked(void) { return conn != BLE_HS_CONN_HANDLE_NONE; }
int crepe_port_ble_open(void) { return conn != BLE_HS_CONN_HANDLE_NONE && closing == BLE_HS_CONN_HANDLE_NONE; }

int crepe_port_ble_send(const uint8_t *p, size_t n)
{
    uint16_t c = conn, mtu = ble_att_mtu(c), chunk;
    uint32_t t0 = crepe_micros();
    if (c == BLE_HS_CONN_HANDLE_NONE || gen != sess_gen)
        return -1;
    chunk = mtu > 23 ? (uint16_t)(mtu - 3) : 20;
    while (n) {
        uint16_t k = n < chunk ? (uint16_t)n : chunk;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(p, k);
        /* notify_custom takes the mbuf whatever happens */
        int rc = om ? ble_gatts_notify_custom(c, tx_handle, om) : BLE_HS_ENOMEM;
        if (rc == 0) {
            p += k;
            n -= k;
        } else if (rc == BLE_HS_ENOMEM && (uint32_t)(crepe_micros() - t0) < CREPE_NET_SEND_MS * 1000u) {
            vTaskDelay(1); /* the controller's buffers are full: wait a moment */
        } else {
            return -1;
        }
    }
    return 0;
}

/* A disconnect does not wait for queued notifications: the CLOSE record
 * just sent would be lost.  The PC disconnects when it reads it; the board
 * does after CREPE_BLE_CLOSE_MS if it has not (timers(), review M2). */
void crepe_port_ble_close(void)
{
    uint16_t c = conn;
    if (c != BLE_HS_CONN_HANDLE_NONE && closing != c) {
        closing = c;
        closing_gen = sess_gen;
        closing_t0 = crepe_micros();
    }
}

static void timers(void)
{
    /* the host task's values first, the time after: it may write peer_t0 at
     * any moment, and a peer_t0 later than now would look 71 minutes old */
    uint16_t p = peer;
    uint32_t p_t0 = peer_t0;
    uint32_t now = crepe_micros();
    if (closing != BLE_HS_CONN_HANDLE_NONE) {
        if (closing != conn || closing_gen != gen)
            closing = BLE_HS_CONN_HANDLE_NONE; /* it ended */
        else if ((uint32_t)(now - closing_t0) >= CREPE_BLE_CLOSE_MS * 1000u) {
            ble_gap_terminate(closing, BLE_ERR_REM_USER_CONN_TERM); /* its end comes as a GAP event */
            closing_t0 = now;
        }
    }
    /* a central that connected but is not (or no longer) the PC being
     * served holds CREPE's one connection: advertising has stopped */
    if (own_stack && p != BLE_HS_CONN_HANDLE_NONE && p != conn &&
        (uint32_t)(now - p_t0) >= CREPE_BLE_IDLE_MS * 1000u) {
        peer_t0 = now;
        ble_gap_terminate(p, BLE_ERR_REM_USER_CONN_TERM);
    }
    /* A connection that failed to be established (0x3e, common on a C3
     * sharing its radio with Wi-Fi) is not reported: NimBLE advertises again
     * by itself, and when that fails it only logs it.  So: nothing connected
     * and nothing advertised for CREPE_BLE_READV_MS - advertise.  Long: a
     * peripheral's CONNECT event comes only once the central's features are
     * read, seconds later on a poor link, and advertising again before that
     * breaks the connection being made (seen on a C3 with 3 s).  With extended
     * advertising the host knows that connection from the start (review L1):
     * while it exists nothing is silent. */
    uint16_t made = adv_conn;
    if (made != BLE_HS_CONN_HANDLE_NONE && ble_gap_conn_find(made, NULL) != 0)
        made = adv_conn = BLE_HS_CONN_HANDLE_NONE; /* it did not last */
    if (own_stack && ble_hs_synced() && p == BLE_HS_CONN_HANDLE_NONE && conn == BLE_HS_CONN_HANDLE_NONE &&
        made == BLE_HS_CONN_HANDLE_NONE && !adv_on()) {
        if (!silent) {
            silent = 1;
            silent_t0 = now;
        } else if ((uint32_t)(now - silent_t0) >= CREPE_BLE_READV_MS * 1000u) {
            silent = 0;
            advertise();
        }
    } else {
        silent = 0;
    }
}

void crepe_port_ble_poll(void)
{
    uint8_t open, gone, broken;
    uint32_t g = 0;
    int took;
    timers();
    portENTER_CRITICAL(&mux);
    open = ev_open;
    gone = ev_gone;
    broken = over;
    ev_open = ev_gone = over = 0;
    if (open)
        g = gen; /* sess_gen moves only once the session before is dropped */
    if (!broken && rn && pn < (int)sizeof pbuf) {
        uint16_t k = (uint16_t)(sizeof pbuf - (size_t)pn);
        if (k > rn)
            k = rn;
        memcpy(pbuf + pn, rbuf, k);
        memmove(rbuf, rbuf + k, (size_t)(rn - k));
        rn = (uint16_t)(rn - k);
        pn += k;
    }
    portEXIT_CRITICAL(&mux);
    if (gone || broken) {
        crepe_net_gone(CREPE_NET_BLE_SLOT);
        pn = 0;
        if (broken)
            crepe_port_ble_close();
    }
    if (open) {
        pn = 0;
        closing = BLE_HS_CONN_HANDLE_NONE;
        crepe_net_gone(CREPE_NET_BLE_SLOT); /* the session before, if any */
        sess_gen = g;
        crepe_net_ble_open(); /* the CHALLENGE */
    }
    if (closing != BLE_HS_CONN_HANDLE_NONE)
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

/* ---- the host task's side ---- */
#if MYNEWT_VAL(BLE_EXT_ADV)
/* NimBLE built with extended advertising (Arduino-ESP32's is) has no legacy
 * ble_gap_adv_* calls: the same advertisement through instance 0, in legacy
 * PDUs that every central sees */
static int fields_to(int (*set)(uint8_t, struct os_mbuf *), const struct ble_hs_adv_fields *f)
{
    struct os_mbuf *om = os_msys_get_pkthdr(BLE_HS_ADV_MAX_SZ, 0);
    int rc;
    if (!om)
        return BLE_HS_ENOMEM;
    rc = ble_hs_adv_set_fields_mbuf(f, om);
    if (rc != 0) {
        os_mbuf_free_chain(om);
        return rc;
    }
    return set(0, om); /* takes the mbuf */
}

static int adv_start(const struct ble_hs_adv_fields *adv, const struct ble_hs_adv_fields *rsp)
{
    struct ble_gap_ext_adv_params a;
    int rc;
    if (ble_gap_ext_adv_active(0))
        return BLE_HS_EALREADY;
    memset(&a, 0, sizeof a);
    a.connectable = 1;
    a.scannable = 1;
    a.legacy_pdu = 1;
    a.own_addr_type = own_addr;
    a.primary_phy = BLE_HCI_LE_PHY_1M;
    a.secondary_phy = BLE_HCI_LE_PHY_1M;
    a.tx_power = 127; /* the controller's choice */
    rc = ble_gap_ext_adv_configure(0, &a, NULL, gap_event, NULL);
    if (rc == 0)
        rc = fields_to(ble_gap_ext_adv_set_data, adv);
    if (rc == 0)
        rc = fields_to(ble_gap_ext_adv_rsp_set_data, rsp);
    if (rc == 0)
        rc = ble_gap_ext_adv_start(0, 0, 0);
    return rc;
}
#else
static int adv_start(const struct ble_hs_adv_fields *adv, const struct ble_hs_adv_fields *rsp)
{
    struct ble_gap_adv_params a;
    int rc = ble_gap_adv_set_fields(adv);
    if (rc == 0)
        rc = ble_gap_adv_rsp_set_fields(rsp);
    if (rc == 0) {
        memset(&a, 0, sizeof a);
        a.conn_mode = BLE_GAP_CONN_MODE_UND;
        a.disc_mode = BLE_GAP_DISC_MODE_GEN;
        rc = ble_gap_adv_start(own_addr, NULL, BLE_HS_FOREVER, &a, gap_event, NULL);
    }
    return rc;
}
#endif

static void advertise(void)
{
    struct ble_hs_adv_fields f, r;
    const char *name = crepe_name();
    size_t ln = strlen(name);
    int rc;
    memset(&f, 0, sizeof f);
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = (ble_uuid128_t *)&svc_uuid; /* the PC lists CREPE boards only */
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    /* the name in the scan response (31 bytes do not hold both): 29 at
     * most, a longer one goes shortened (review L3) */
    memset(&r, 0, sizeof r);
    r.name = (const uint8_t *)name;
    r.name_len = (uint8_t)(ln > 29 ? 29 : ln);
    r.name_is_complete = ln <= 29;
    rc = adv_start(&f, &r);
    /* the host task's (or the crepe task's, timers()): ESP_LOG, not
     * crepe_logf (review L4) */
    if (rc != 0 && rc != BLE_HS_EALREADY)
        ESP_LOGW("crepe", "BLE advertising did not start (%d)", rc);
}

static void ended(uint16_t c)
{
    if (c == peer)
        peer_t0 = crepe_micros(); /* still connected, or about to go */
    if (c != conn)
        return;
    conn = BLE_HS_CONN_HANDLE_NONE;
    portENTER_CRITICAL(&mux);
    ev_open = 0; /* a session not yet begun is not begun at all */
    rn = 0;
    ev_gone = 1;
    portEXIT_CRITICAL(&mux);
}

static int gap_event(struct ble_gap_event *e, void *arg)
{
    (void)arg;
    switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (e->connect.status != 0) {
            if (own_stack)
                advertise();
        } else {
            peer_t0 = crepe_micros();
            peer = e->connect.conn_handle;
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        if (e->disconnect.conn.conn_handle == peer)
            peer = BLE_HS_CONN_HANDLE_NONE;
        ended(e->disconnect.conn.conn_handle);
        if (own_stack)
            advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (e->subscribe.attr_handle != tx_handle)
            break;
        if (e->subscribe.cur_notify) {
            if (conn != BLE_HS_CONN_HANDLE_NONE && conn != e->subscribe.conn_handle)
                break; /* one PC at a time: the first keeps it */
            conn = e->subscribe.conn_handle;
            portENTER_CRITICAL(&mux);
            gen++;
            rn = 0;
            ev_open = 1;
            portEXIT_CRITICAL(&mux);
        } else {
            ended(e->subscribe.conn_handle);
        }
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
#if MYNEWT_VAL(BLE_EXT_ADV)
        /* an extended advertising set also ends this way when a central
         * connects (reason 0): one connection, so no advertising then; the
         * disconnect starts it again */
        if (e->adv_complete.reason == 0) {
            adv_conn = e->adv_complete.conn_handle;
            break;
        }
#endif
        if (own_stack)
            advertise();
        break;
    default:
        break;
    }
    return 0;
}

int crepe_ble_gap_event(void *event) { return gap_event((struct ble_gap_event *)event, NULL); }

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &own_addr);
    advertise();
}

static void on_reset(int reason) { crepe_logf("crepe: BLE host reset (%d)", reason); }

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run(); /* until nimble_port_stop() */
    nimble_port_freertos_deinit();
}

int crepe_start_ble(const char *name)
{
    if (own_stack)
        return 0;
    if (name)
        crepe_set_name(name);
    if (nimble_port_init() != ESP_OK) {
        crepe_logf("crepe: BLE did not start (nimble_port_init)");
        return -1;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (crepe_ble_register() != 0) {
        crepe_logf("crepe: BLE did not start (GATT service)");
        nimble_port_deinit(); /* a later call may try again (review L4) */
        return -1;
    }
    ble_svc_gap_device_name_set(crepe_name());
    /* NimBLE logs every notification at INFO: on the BLE link that would be
     * a LOG frame for each frame sent.  Global: the program's NimBLE INFO
     * lines go too (with crepe_ble_register the program chooses) */
    esp_log_level_set("NimBLE", ESP_LOG_WARN);
    own_stack = 1;
    nimble_port_freertos_init(host_task);
    crepe_logf("crepe: BLE link as %s", crepe_name());
    return 0;
}
#endif
#endif
#endif
