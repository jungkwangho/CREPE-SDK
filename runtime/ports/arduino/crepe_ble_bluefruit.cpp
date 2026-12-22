/* crepe_ble_bluefruit.cpp - the network link over BLE (docs/protocol.md 12.6)
 * on the Adafruit nRF52 Arduino core's Bluefruit library (the SoftDevice):
 * Pro Micro nRF52840 / nice!nano, Feather nRF52.  The GATT service of the
 * other ports (RX written by the PC, TX notified to it) carrying the same
 * records.  crepe_net.c does the authentication on its BLE slot; this file
 * moves the bytes, and gives crepe_net.c what a network port gives (this
 * chip has no TCP: those slots never open).
 *
 * On with -DCREPE_NET_BLE=1 in build_flags and the project's crepe.key; the
 * conditions on the first line are the command line's, so that PlatformIO's
 * dependency finder (chain+) leaves Bluefruit out of other builds.
 *
 * crepe_start_ble(name): CREPE starts Bluefruit and advertises (one
 * connection at a time).  A program that runs Bluefruit itself calls
 * crepe_ble_register() after its Bluefruit.begin() and before it advertises:
 * the service is added, and the program advertises the board (with the
 * service, or `crepe shell --ble` does not list it).  Its own notifications
 * share the SoftDevice's queue with CREPE's: one may be refused (notify()
 * returns false) while the shell is busy.
 *
 * Tasks: Bluefruit's BLE task (above the loop task) calls the service's
 * callbacks; they only note what happened and keep what was written.  The
 * task that runs crepe_poll() takes it (crepe_port_ble_poll) and does the
 * rest, notifications included; other tasks' frames wait in the send queue
 * (crepe_net_nrf52_may_send).  Everybody is a task, so stopping the scheduler
 * for a moment (Guard) is the lock: SoftDevice calls are allowed inside it
 * (they are not with interrupts masked), and Bluefruit cannot delete a
 * connection meanwhile.
 */
#if defined(ARDUINO_NRF52_ADAFRUIT) && !defined(CREPE_PORT_HOST) && CREPE_NET && CREPE_NET_BLE
#include <Arduino.h>
#include <bluefruit.h>
#include "crepe.h"

#if CREPE_ENABLED && CREPE_NET && CREPE_NET_BLE
#include <string.h>
#include <nrf_soc.h>
#include <nrf_sdm.h>
#include "crepe_net.h"

#ifndef CREPE_NET_SEND_MS
#define CREPE_NET_SEND_MS 300 /* the record is given up (crepe_net.h) */
#endif
#ifndef CREPE_BLE_RX
#define CREPE_BLE_RX 1024 /* written, not yet taken by crepe_poll() */
#endif
#ifndef CREPE_BLE_IDLE_MS
#define CREPE_BLE_IDLE_MS 5000 /* a connection with CREPE's notifications off is ended */
#endif
#ifndef CREPE_BLE_CLOSE_MS
#define CREPE_BLE_CLOSE_MS 1000 /* after a CLOSE record the PC disconnects; else the board does */
#endif
#define ATT_MAX 244 /* the most Bluefruit's MTU (247) carries */
#define NONE BLE_CONN_HANDLE_INVALID

/* 6484a5c7-9703-4ef8-9404-d1bee4395abd (service), ...c8 (RX), ...c9 (TX),
 * little-endian */
#define CREPE_UUID(b) {0xbd, 0x5a, 0x39, 0xe4, 0xbe, 0xd1, 0x04, 0x94, 0xf8, 0x4e, 0x03, 0x97, b, 0xa5, 0x84, 0x64}
static const uint8_t svc_uuid[16] = CREPE_UUID(0xc7);
static const uint8_t rx_uuid[16] = CREPE_UUID(0xc8);
static const uint8_t tx_uuid[16] = CREPE_UUID(0xc9);

struct Guard {
    Guard() { vTaskSuspendAll(); }
    ~Guard() { (void)xTaskResumeAll(); }
};

/* Times in RTOS ticks: micros() starts again every 67 s in a sketch that
 * turned the cycle counter on (dwt_enable) */
static uint32_t now_ticks(void) { return xTaskGetTickCount(); }
#define TICKS(ms) ((uint32_t)pdMS_TO_TICKS(ms))

/* ---- under Guard ---- */
/* the PC that turned on TX notifications (the one CREPE serves), and the one
 * connection, subscribed or not, with since when its notifications are off */
static volatile uint16_t conn = NONE;
static uint16_t peer = NONE;
static uint32_t peer_t0;
/* bumped at every subscription and its end: a send for the session before
 * goes nowhere, even when a new connection got the same handle */
static uint32_t gen;
static uint8_t ev_open, ev_gone, over;
static uint8_t rbuf[CREPE_BLE_RX];
static uint16_t rn;

/* ---- the polling task's ---- */
static TaskHandle_t poller;
static uint32_t sess_gen;          /* the subscription its slot serves */
static uint16_t closing = NONE;    /* a CLOSE was sent on it at closing_t0 */
static uint32_t closing_t0, closing_gen;
static uint8_t pbuf[512];
static int pn;
static uint8_t registered, own_stack, begin_failed;

/* ---- Bluefruit's BLE task ---- */
static void ended(uint16_t h) /* under Guard */
{
    if (h == peer)
        peer_t0 = now_ticks(); /* still connected, or about to go */
    if (conn == NONE || h != conn)
        return;
    conn = NONE;
    gen++;
    ev_open = 0; /* a session not yet begun is not begun at all */
    rn = 0;
    ev_gone = 1;
}

class CrepeService : public BLEService
{
public:
    CrepeService() : BLEService(BLEUuid(svc_uuid)) {}

protected:
    void svc_connect_hdl(uint16_t h) override
    {
        Guard g;
        BLEConnection *c = Bluefruit.Connection(h);
        if (!c || c->getRole() != BLE_GAP_ROLE_PERIPH)
            return; /* the program's own link as a central */
        if (peer == NONE) {
            peer = h;
            peer_t0 = now_ticks();
        }
    }
    void svc_disconnect_hdl(uint16_t h) override
    {
        Guard g;
        ended(h);
        if (h == peer)
            peer = NONE;
    }
};

static CrepeService svc;
static BLECharacteristic rx_chr{BLEUuid(rx_uuid)}, tx_chr{BLEUuid(tx_uuid)};

static void on_write(uint16_t h, BLECharacteristic *chr, uint8_t *data, uint16_t len)
{
    Guard g;
    (void)chr;
    if (h != conn)
        return; /* not the PC being served */
    if ((size_t)rn + len <= sizeof rbuf) {
        memcpy(rbuf + rn, data, len);
        rn = (uint16_t)(rn + len);
    } else {
        over = 1; /* the PC writes faster than the board reads: the stream is broken */
    }
}

static void on_cccd(uint16_t h, BLECharacteristic *chr, uint16_t value)
{
    Guard g;
    (void)chr;
    if (!(value & BLE_GATT_HVX_NOTIFICATION)) {
        ended(h);
        return;
    }
    if (conn != NONE && conn != h)
        return; /* one PC at a time: the first keeps it */
    conn = h;
    gen++;
    rn = 0;
    over = 0;
    ev_open = 1;
}

/* ---- the polling task's side (crepe_net.h) ---- */
extern "C" {

int crepe_port_ble_linked(void) { return conn != NONE; }
int crepe_port_ble_open(void) { return conn != NONE && closing == NONE; }

int crepe_port_ble_send(const uint8_t *p, size_t n)
{
    uint32_t t0 = now_ticks();
    while (n) {
        uint32_t rc;
        uint16_t k;
        {
            Guard g;
            BLEConnection *c = conn == NONE ? NULL : Bluefruit.Connection(conn);
            if (!c || gen != sess_gen)
                return -1;
            uint16_t mtu = c->getMtu(), most = mtu > 23 ? (uint16_t)(mtu - 3) : 20;
            if (most > ATT_MAX)
                most = ATT_MAX;
            k = n < most ? (uint16_t)n : most;
            ble_gatts_hvx_params_t hvx;
            memset(&hvx, 0, sizeof hvx);
            hvx.handle = tx_chr.handles().value_handle;
            hvx.type = BLE_GATT_HVX_NOTIFICATION;
            hvx.p_len = &k;
            hvx.p_data = p;
            /* not Bluefruit's notify(): it waits on an object the BLE task
             * deletes at a disconnect */
            rc = sd_ble_gatts_hvx(conn, &hvx);
        }
        if (rc == NRF_SUCCESS) {
            p += k;
            n -= k;
            t0 = now_ticks(); /* given up only when nothing goes: a small MTU needs many */
        } else if (rc != NRF_ERROR_RESOURCES || (uint32_t)(now_ticks() - t0) >= TICKS(CREPE_NET_SEND_MS)) {
            return -1;
        } else {
            vTaskDelay(1); /* the SoftDevice's queue is full: wait a moment */
        }
    }
    return 0;
}

/* A disconnect does not wait for queued notifications: the CLOSE record
 * just sent would be lost.  The PC disconnects when it reads it; the board
 * does after CREPE_BLE_CLOSE_MS if it has not (timers()). */
void crepe_port_ble_close(void)
{
    Guard g;
    if (conn == NONE || closing == conn)
        return;
    closing = conn;
    closing_gen = sess_gen;
    closing_t0 = now_ticks();
}

static void timers(void)
{
    Guard g;
    uint32_t now = now_ticks();
    if (closing != NONE) {
        if (closing != conn || closing_gen != gen) {
            closing = NONE; /* it ended */
        } else if ((uint32_t)(now - closing_t0) >= TICKS(CREPE_BLE_CLOSE_MS)) {
            if (own_stack) {
                sd_ble_gap_disconnect(closing, BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION); /* its end comes as a callback */
                closing_t0 = now;
            } else {
                /* the program's connection stays (an app that turned on every
                 * notification): not served until it subscribes again */
                ended(closing);
                closing = NONE;
            }
        }
    }
    /* a central that connected but is not (or no longer) the PC being
     * served holds CREPE's one connection: advertising has stopped */
    if (own_stack && peer != NONE && peer != conn && (uint32_t)(now - peer_t0) >= TICKS(CREPE_BLE_IDLE_MS)) {
        peer_t0 = now;
        sd_ble_gap_disconnect(peer, BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    }
}

void crepe_port_ble_poll(void)
{
    uint8_t open, gone, broken;
    uint32_t at = 0;
    int took;
    timers();
    {
        Guard g;
        open = ev_open;
        gone = ev_gone;
        broken = over;
        ev_open = ev_gone = over = 0;
        if (open)
            at = gen; /* sess_gen moves only once the session before is dropped */
    }
    if (gone || broken) {
        crepe_net_gone(CREPE_NET_BLE_SLOT);
        pn = 0;
        if (broken)
            crepe_port_ble_close();
    }
    if (open) {
        pn = 0;
        closing = NONE;
        crepe_net_gone(CREPE_NET_BLE_SLOT); /* the session before, if any */
        sess_gen = at;
        crepe_net_ble_open(); /* the CHALLENGE */
    }
    {
        /* what a subscription that began meanwhile wrote stays for its turn */
        Guard g;
        if (gen == sess_gen && !over && rn && pn < (int)sizeof pbuf) {
            uint16_t n = (uint16_t)(sizeof pbuf - (size_t)pn);
            if (n > rn)
                n = rn;
            memcpy(pbuf + pn, rbuf, n);
            memmove(rbuf, rbuf + n, (size_t)(rn - n));
            rn = (uint16_t)(rn - n);
            pn += n;
        }
    }
    if (closing != NONE)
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

/* ---- what a network port gives besides (crepe_net.h) ---- */
int crepe_port_net_send(int slot, const uint8_t *p, size_t n)
{
    (void)slot;
    (void)p;
    (void)n;
    return -1; /* no TCP on this chip */
}
void crepe_port_net_close(int slot) { (void)slot; }

void crepe_port_net_poll(void)
{
#if defined(USE_TINYUSB)
    /* the PC closed the serial port: its session ends (crepe_net.h) */
    static uint8_t dtr;
    uint8_t now = Serial.dtr() ? 1 : 0;
    if (now != dtr) {
        dtr = now;
        crepe_serial_closed = !now;
    }
#endif
    poller = xTaskGetCurrentTaskHandle();
    if (registered)
        crepe_port_ble_poll();
}

/* may this task send a frame now (crepe_txq.c), and the last word when the
 * record is made (crepe_net.c): while a PC is connected over BLE only the
 * task that polls - the BLE task would wait for a queue it empties */
int crepe_net_nrf52_sender_ok(void) { return xTaskGetCurrentTaskHandle() == poller; }

uint8_t crepe_net_nrf52_may_send(void)
{
    if (crepe_port_ble_linked() || CREPE_LINK_IS_NET(crepe_active_link))
        return (uint8_t)crepe_net_nrf52_sender_ok();
    return 1;
}

/* asked only once a PC has subscribed, so the SoftDevice is on: its pool
 * fills again within a few ms */
void crepe_port_random(uint8_t *p, size_t n)
{
    while (n) {
        uint8_t have = 0;
        (void)sd_rand_application_bytes_available_get(&have);
        uint8_t k = n < have ? (uint8_t)n : have;
        if (k && sd_rand_application_vector_get(p, k) == NRF_SUCCESS) {
            p += k;
            n -= k;
        } else {
            vTaskDelay(1);
        }
    }
}

/* RESET: the RET is on its way; let it out, end the connection, restart */
void crepe_port_restart(void)
{
    Serial.flush();
    delay(100);
    {
        Guard g;
        if (conn != NONE)
            sd_ble_gap_disconnect(conn, BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
        if (peer != NONE && peer != conn)
            sd_ble_gap_disconnect(peer, BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    }
    delay(50);
    NVIC_SystemReset();
}

/* The board's name: CREPE-xxxx, the end of the chip's ID as the Zephyr port
 * reads it (the same board keeps its name), unless the program names it. */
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
    if (!board_name[0])
        snprintf(board_name, sizeof board_name, "CREPE-%04x", (unsigned)(NRF_FICR->DEVICEID[0] & 0xFFFFu));
    return board_name;
}

int crepe_ble_register(void)
{
    uint8_t on = 0;
    if (registered)
        return 0;
    (void)sd_softdevice_is_enabled(&on);
    if (!on) {
        crepe_logf("crepe: crepe_ble_register() comes after Bluefruit.begin()");
        return -1;
    }
    rx_chr.setProperties(CHR_PROPS_WRITE | CHR_PROPS_WRITE_WO_RESP);
    rx_chr.setPermission(SECMODE_NO_ACCESS, SECMODE_OPEN);
    rx_chr.setMaxLen(ATT_MAX);
    rx_chr.setWriteCallback(on_write, false); /* in the BLE task, in order */
    tx_chr.setProperties(CHR_PROPS_NOTIFY);
    tx_chr.setPermission(SECMODE_OPEN, SECMODE_NO_ACCESS);
    tx_chr.setMaxLen(ATT_MAX);
    tx_chr.setCccdWriteCallback(on_cccd, false);
    if (svc.begin() != ERROR_NONE || rx_chr.begin() != ERROR_NONE || tx_chr.begin() != ERROR_NONE) {
        crepe_logf("crepe: BLE did not take the service");
        return -1;
    }
    registered = 1;
    return 0;
}

/* connections are seen through the service */
int crepe_ble_gap_event(void *event)
{
    (void)event;
    return 0;
}

int crepe_start_ble(const char *name)
{
    uint8_t on = 0;
    if (own_stack)
        return 0;
    if (begin_failed)
        return -1; /* the SoftDevice is half set up until a restart */
    (void)sd_softdevice_is_enabled(&on);
    if (on) { /* its advertisement and name are not CREPE's to change */
        crepe_logf("crepe: the program runs Bluefruit itself: crepe_ble_register() instead of crepe_start_ble()");
        return -1;
    }
    if (name)
        crepe_set_name(name);
    Bluefruit.autoConnLed(false); /* the LED stays the sketch's */
    Bluefruit.configPrphBandwidth(BANDWIDTH_MAX);
    if (!Bluefruit.begin()) {
        begin_failed = 1;
        crepe_logf("crepe: BLE did not start (Bluefruit.begin)");
        return -1;
    }
    if (crepe_ble_register() != 0)
        return -1;
    Bluefruit.setName(crepe_name());
    /* the service in the advertisement (the PC lists CREPE boards only), the
     * name in the scan response: 31 bytes do not hold both */
    Bluefruit.Advertising.clearData();
    Bluefruit.ScanResponse.clearData();
    Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
    Bluefruit.Advertising.addService(svc);
    Bluefruit.ScanResponse.addName();
    Bluefruit.Advertising.restartOnDisconnect(true);
    if (!Bluefruit.Advertising.start(0)) {
        crepe_logf("crepe: BLE advertising did not start");
        return -1;
    }
    own_stack = 1;
    crepe_logf("crepe: BLE link as %s", crepe_name());
    return 0;
}

} /* extern "C" */
#endif
#endif
