/* crepe_ble_bluedroid.c - the network link over BLE (docs/protocol.md 12.6) on
 * ESP-IDF's Bluedroid: the classic ESP32 under Arduino-ESP32 (its build has
 * Bluedroid, not NimBLE), or an ESP-IDF project that chose Bluedroid.  The
 * same GATT service as crepe_ble_nimble.c (RX written by the PC, TX notified
 * to it) carrying the same records; crepe_net.c does the authentication on
 * its BLE slot, this file moves the bytes.
 *
 * Only crepe_start_ble(name): CREPE starts Bluedroid (when the program has
 * not) and owns BLE's GAP and GATTS callbacks - Bluedroid has one of each,
 * so a program with its own GATT server or advertising cannot use this.  crepe_ble_register
 * and crepe_ble_gap_event (a program running the stack itself) are NimBLE's.
 *
 * Threads: Bluedroid's BTC task calls the GAP and GATTS callbacks; they only
 * note what happened and keep what was written.  The crepe task takes it
 * (crepe_port_ble_poll, from crepe_poll) and does the rest.  Notifications
 * are posted to the BTC task by the crepe task or the call worker
 * (crepe_port_ble_send), never waited for there.
 */
#if defined(ESP_PLATFORM) && !defined(CREPE_PORT_HOST) && !defined(__ZEPHYR__)
#include "crepe.h"

#if CREPE_ENABLED && CREPE_NET && CREPE_NET_BLE
#include "sdkconfig.h"
#if defined(CONFIG_BT_BLUEDROID_ENABLED) && !defined(CONFIG_BT_NIMBLE_ENABLED)
#if !defined(CONFIG_BT_GATTS_ENABLE) || !defined(CONFIG_BT_BLE_42_FEATURES_SUPPORTED)
#error "CREPE_NET_BLE on Bluedroid needs the GATT server and the BLE 4.2 API (CONFIG_BT_GATTS_ENABLE, CONFIG_BT_BLE_42_FEATURES_SUPPORTED)"
#endif
#if defined(ARDUINO)
/* Arduino frees the BLE controller's memory before setup() unless a BLE
 * library is linked: this header's constructor says one is */
#if defined(__has_include) && !__has_include("esp32-hal-alloc-ble-mem.h")
#error "CREPE_NET_BLE on Arduino-ESP32 needs a newer core (one with esp32-hal-alloc-ble-mem.h): update the espressif32 platform"
#endif
#include "esp32-hal-alloc-ble-mem.h"
#include "esp32-hal-bt.h"
#endif
#include <string.h>
#include "crepe_net.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gatts_api.h"
#include "esp_gatt_common_api.h"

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
#define CREPE_BLE_APP 0x4352 /* the GATTS application id ("CR") */
#define NONE 0xFFFF          /* no connection (Bluedroid's conn_id is a u16) */

/* 6484a5c7-9703-4ef8-9404-d1bee4395abd (service), ...c8 (RX), ...c9 (TX):
 * little-endian, as Bluedroid wants them */
#define CREPE_UUID(b) {0xbd, 0x5a, 0x39, 0xe4, 0xbe, 0xd1, 0x04, 0x94, 0xf8, 0x4e, 0x03, 0x97, b, 0xa5, 0x84, 0x64}
static const uint8_t svc_uuid[16] = CREPE_UUID(0xc7);
static const uint8_t rx_uuid[16] = CREPE_UUID(0xc8);
static const uint8_t tx_uuid[16] = CREPE_UUID(0xc9);
static const uint16_t primary_uuid = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t chr_decl_uuid = ESP_GATT_UUID_CHAR_DECLARE;
static const uint16_t ccc_uuid = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;
static const uint8_t rx_props = ESP_GATT_CHAR_PROP_BIT_WRITE | ESP_GATT_CHAR_PROP_BIT_WRITE_NR;
static const uint8_t tx_props = ESP_GATT_CHAR_PROP_BIT_NOTIFY;
static uint8_t ccc_val[2];

enum { A_SVC, A_RX_CHR, A_RX_VAL, A_TX_CHR, A_TX_VAL, A_TX_CCC, A_N };
static const esp_gatts_attr_db_t table[A_N] = {
    [A_SVC] = {{ESP_GATT_AUTO_RSP},
               {ESP_UUID_LEN_16, (uint8_t *)&primary_uuid, ESP_GATT_PERM_READ, 16, 16, (uint8_t *)svc_uuid}},
    [A_RX_CHR] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_16, (uint8_t *)&chr_decl_uuid, ESP_GATT_PERM_READ, 1, 1, (uint8_t *)&rx_props}},
    [A_RX_VAL] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_128, (uint8_t *)rx_uuid, ESP_GATT_PERM_WRITE, 512, 0, NULL}},
    [A_TX_CHR] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_16, (uint8_t *)&chr_decl_uuid, ESP_GATT_PERM_READ, 1, 1, (uint8_t *)&tx_props}},
    [A_TX_VAL] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_128, (uint8_t *)tx_uuid, ESP_GATT_PERM_READ, 512, 0, NULL}},
    [A_TX_CCC] = {{ESP_GATT_AUTO_RSP},
                  {ESP_UUID_LEN_16, (uint8_t *)&ccc_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE, 2, 2, ccc_val}},
};
static uint16_t handles[A_N];
static volatile esp_gatt_if_t gif = ESP_GATT_IF_NONE;
static uint8_t own_stack;

/* the PC that turned on TX notifications: the one connection CREPE serves */
static volatile uint16_t conn = NONE;
static volatile uint16_t mtu = 23;
/* bumped at every subscription: a send for the session before goes nowhere,
 * even when a new connection got the same id (NimBLE port, review L1) */
static volatile uint32_t gen;
static uint32_t sess_gen; /* the crepe task's: the subscription its slot serves */
/* the one connection, subscribed or not, its address (to end it) and since
 * when it has had CREPE's notifications off */
static volatile uint16_t peer = NONE;
static esp_bd_addr_t peer_bda;
static volatile uint32_t peer_t0;
/* the crepe task's: a CLOSE was sent on this connection at closing_t0 */
static uint16_t closing = NONE;
static uint32_t closing_t0, closing_gen;

/* from the BTC task to the crepe task, under mux */
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t ev_open, ev_gone, over;
static uint8_t rbuf[CREPE_BLE_RX];
static uint16_t rn;
/* the crepe task's: bytes taken, not yet accepted by crepe_net_rx */
static uint8_t pbuf[512];
static int pn;

/* the advertisement: flags, the service (the PC lists CREPE boards only);
 * the name in the scan response (31 bytes do not hold both) */
static uint8_t adv_data[3 + 18], rsp_data[31];
static uint8_t adv_rsp_len;
static uint8_t adv_pending; /* the BTC task's: 1 data, 2 scan response, not yet set */
static esp_ble_adv_params_t adv_params = {
    .adv_int_min = 0x30, /* 30 ms */
    .adv_int_max = 0x60, /* 60 ms */
    .adv_type = ADV_TYPE_IND,
    .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .channel_map = ADV_CHNL_ALL,
    .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};

static void advertise(void)
{
    esp_err_t rc = esp_ble_gap_start_advertising(&adv_params);
    /* the BTC task's: ESP_LOG, not crepe_logf */
    if (rc != ESP_OK)
        ESP_LOGW("crepe", "BLE advertising did not start (%d)", (int)rc);
}

static void set_adv_data(void)
{
    esp_err_t r1, r2;
    const char *name = crepe_name();
    size_t ln = strlen(name), i = 0;
    adv_data[i++] = 2;
    adv_data[i++] = ESP_BLE_AD_TYPE_FLAG;
    adv_data[i++] = ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT;
    adv_data[i++] = 17;
    adv_data[i++] = ESP_BLE_AD_TYPE_128SRV_CMPL;
    memcpy(adv_data + i, svc_uuid, 16);
    /* 29 bytes of name at most, a longer one goes shortened */
    if (ln > 29)
        ln = 29;
    rsp_data[0] = (uint8_t)(ln + 1);
    rsp_data[1] = strlen(name) > 29 ? ESP_BLE_AD_TYPE_NAME_SHORT : ESP_BLE_AD_TYPE_NAME_CMPL;
    memcpy(rsp_data + 2, name, ln);
    adv_rsp_len = (uint8_t)(ln + 2);
    esp_ble_gap_set_device_name(name);
    adv_pending = 3;
    r1 = esp_ble_gap_config_adv_data_raw(adv_data, sizeof adv_data);
    r2 = esp_ble_gap_config_scan_rsp_data_raw(rsp_data, adv_rsp_len);
    if (r1 != ESP_OK || r2 != ESP_OK) {
        /* its event never comes: the other's starts advertising with the
         * data it has, if it was set (review L5) */
        adv_pending = 0;
        ESP_LOGW("crepe", "BLE advertising data not set (%d %d)", (int)r1, (int)r2);
    }
}

/* ---- the crepe task's side (crepe_net.h) ---- */
int crepe_port_ble_linked(void) { return conn != NONE; }
int crepe_port_ble_open(void) { return conn != NONE && closing == NONE; }

int crepe_port_ble_send(const uint8_t *p, size_t n)
{
    uint16_t c = conn, chunk = (uint16_t)(mtu > 23 ? mtu - 3 : 20);
    uint32_t t0 = crepe_micros();
    if (c == NONE || gen != sess_gen || gif == ESP_GATT_IF_NONE)
        return -1;
    while (n) {
        uint16_t k = n < chunk ? (uint16_t)n : chunk;
        /* the controller's buffers for this connection: none free, wait a
         * moment (the notification is posted, not sent, by the call) */
        if (esp_ble_get_cur_sendable_packets_num(c) == 0) {
            if ((uint32_t)(crepe_micros() - t0) >= CREPE_NET_SEND_MS * 1000u)
                return -1;
            vTaskDelay(1);
            continue;
        }
        if (esp_ble_gatts_send_indicate(gif, c, handles[A_TX_VAL], k, (uint8_t *)p, false) != ESP_OK)
            return -1;
        p += k;
        n -= k;
    }
    return 0;
}

/* A disconnect does not wait for queued notifications: the CLOSE record
 * just sent would be lost.  The PC disconnects when it reads it; the board
 * does after CREPE_BLE_CLOSE_MS if it has not (timers()). */
void crepe_port_ble_close(void)
{
    uint16_t c = conn;
    if (c != NONE && closing != c) {
        closing = c;
        closing_gen = sess_gen;
        closing_t0 = crepe_micros();
    }
}

static void terminate(void)
{
    esp_bd_addr_t a;
    portENTER_CRITICAL(&mux);
    memcpy(a, peer_bda, sizeof a);
    portEXIT_CRITICAL(&mux);
    esp_ble_gap_disconnect(a); /* its end comes as a GATTS event */
}

static void timers(void)
{
    /* the BTC task's values first, the time after: a peer_t0 later than now
     * would look 71 minutes old */
    uint16_t p = peer;
    uint32_t p_t0 = peer_t0;
    uint32_t now = crepe_micros();
    if (closing != NONE) {
        if (closing != conn || closing_gen != gen)
            closing = NONE; /* it ended */
        else if ((uint32_t)(now - closing_t0) >= CREPE_BLE_CLOSE_MS * 1000u) {
            terminate();
            closing_t0 = now;
        }
    }
    /* a central that connected but is not (or no longer) the PC being
     * served holds CREPE's one connection: advertising has stopped */
    if (own_stack && p != NONE && p != conn && (uint32_t)(now - p_t0) >= CREPE_BLE_IDLE_MS * 1000u) {
        peer_t0 = now;
        terminate();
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
        closing = NONE;
        crepe_net_gone(CREPE_NET_BLE_SLOT); /* the session before, if any */
        sess_gen = g;
        crepe_net_ble_open(); /* the CHALLENGE */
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

/* ---- the BTC task's side ---- */
static void ended(uint16_t c)
{
    if (c == peer)
        peer_t0 = crepe_micros(); /* still connected, or about to go */
    if (c != conn)
        return;
    conn = NONE;
    portENTER_CRITICAL(&mux);
    ev_open = 0; /* a session not yet begun is not begun at all */
    rn = 0;
    ev_gone = 1;
    portEXIT_CRITICAL(&mux);
}

static void written(uint16_t c, uint16_t h, const uint8_t *v, uint16_t n)
{
    if (h == handles[A_TX_CCC] && n == 2) {
        if (v[0] & 0x01) {
            if (conn != NONE && conn != c)
                return; /* one PC at a time: the first keeps it */
            conn = c;
            portENTER_CRITICAL(&mux);
            gen++;
            rn = 0;
            ev_open = 1;
            portEXIT_CRITICAL(&mux);
        } else {
            ended(c);
        }
        return;
    }
    if (h != handles[A_RX_VAL] || c != conn)
        return; /* not the PC being served: dropped */
    portENTER_CRITICAL(&mux);
    if (rn + n <= sizeof rbuf) {
        memcpy(rbuf + rn, v, n);
        rn = (uint16_t)(rn + n);
    } else {
        over = 1; /* the PC writes faster than the board reads: the stream is broken */
    }
    portEXIT_CRITICAL(&mux);
}

static void gatts_event(esp_gatts_cb_event_t e, esp_gatt_if_t i, esp_ble_gatts_cb_param_t *p)
{
    switch (e) {
    case ESP_GATTS_REG_EVT:
        if (p->reg.app_id != CREPE_BLE_APP)
            break;
        if (p->reg.status != ESP_GATT_OK) {
            ESP_LOGW("crepe", "BLE: GATT application not registered (%d)", (int)p->reg.status);
            break;
        }
        gif = i;
        set_adv_data();
        esp_ble_gatts_create_attr_tab(table, i, A_N, 0);
        break;
    case ESP_GATTS_CREAT_ATTR_TAB_EVT:
        if (i != gif)
            break;
        if (p->add_attr_tab.status != ESP_GATT_OK || p->add_attr_tab.num_handle != A_N) {
            ESP_LOGW("crepe", "BLE: GATT service not made (%d)", (int)p->add_attr_tab.status);
            break;
        }
        memcpy(handles, p->add_attr_tab.handles, sizeof handles);
        esp_ble_gatts_start_service(handles[A_SVC]);
        break;
    case ESP_GATTS_CONNECT_EVT:
        if (i != gif)
            break;
        /* the controller stopped advertising: CREPE serves one connection */
        portENTER_CRITICAL(&mux);
        memcpy(peer_bda, p->connect.remote_bda, sizeof peer_bda);
        portEXIT_CRITICAL(&mux);
        peer_t0 = crepe_micros();
        peer = p->connect.conn_id;
        mtu = 23;
        break;
    case ESP_GATTS_DISCONNECT_EVT:
        if (i != gif)
            break;
        if (p->disconnect.conn_id == peer)
            peer = NONE;
        ended(p->disconnect.conn_id);
        {
            /* the stack keeps its own copy of the value (review L3) */
            static const uint8_t off[2] = {0, 0};
            esp_ble_gatts_set_attr_value(handles[A_TX_CCC], 2, off);
        }
        /* the name as it is now (crepe_set_name after crepe_start_ble);
         * advertising starts once both data are set (gap_event) */
        if (own_stack)
            set_adv_data();
        break;
    case ESP_GATTS_MTU_EVT:
        if (i == gif && p->mtu.conn_id == peer)
            mtu = p->mtu.mtu;
        break;
    case ESP_GATTS_WRITE_EVT:
        if (i == gif && !p->write.is_prep)
            written(p->write.conn_id, p->write.handle, p->write.value, p->write.len);
        break;
    default:
        break;
    }
}

static void gap_event(esp_gap_ble_cb_event_t e, esp_ble_gap_cb_param_t *p)
{
    switch (e) {
    case ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT:
        adv_pending &= (uint8_t)~1u;
        if (!adv_pending)
            advertise();
        break;
    case ESP_GAP_BLE_SCAN_RSP_DATA_RAW_SET_COMPLETE_EVT:
        adv_pending &= (uint8_t)~2u;
        if (!adv_pending)
            advertise();
        break;
    case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
        if (p->adv_start_cmpl.status != ESP_BT_STATUS_SUCCESS)
            ESP_LOGW("crepe", "BLE advertising did not start (status %d)", (int)p->adv_start_cmpl.status);
        break;
    default:
        break;
    }
}

int crepe_ble_register(void) { return -1; }  /* NimBLE's (the file's top) */
int crepe_ble_gap_event(void *event)
{
    (void)event;
    return 0;
}

static int start_stack(void)
{
#if defined(ARDUINO)
    if (!btStarted() && !btStartMode(BT_MODE_BLE))
        return -1;
#else
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
        esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
#if defined(CONFIG_IDF_TARGET_ESP32)
        /* BLE only: Classic's memory is not needed (review L4: not in dual mode) */
        if (cfg.mode == ESP_BT_MODE_BLE)
            esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
#endif
        if (esp_bt_controller_init(&cfg) != ESP_OK)
            return -1;
    }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
        /* the mode must be the init config's (dual mode included) */
        esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
        if (esp_bt_controller_enable((esp_bt_mode_t)cfg.mode) != ESP_OK)
            return -1;
    }
#endif
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_UNINITIALIZED && esp_bluedroid_init() != ESP_OK)
        return -1;
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED && esp_bluedroid_enable() != ESP_OK)
        return -1;
    return esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED ? 0 : -1;
}

int crepe_start_ble(const char *name)
{
    if (own_stack)
        return 0;
    if (name)
        crepe_set_name(name);
    if (start_stack() != 0) {
        crepe_logf("crepe: BLE did not start (Bluedroid)");
        return -1;
    }
    if (esp_ble_gatts_register_callback(gatts_event) != ESP_OK || esp_ble_gap_register_callback(gap_event) != ESP_OK) {
        crepe_logf("crepe: BLE did not start (callbacks)");
        return -1;
    }
    esp_ble_gatt_set_local_mtu(517);
    own_stack = 1;
    if (esp_ble_gatts_app_register(CREPE_BLE_APP) != ESP_OK) {
        own_stack = 0;
        crepe_logf("crepe: BLE did not start (GATT application)");
        return -1;
    }
    crepe_logf("crepe: BLE link as %s", crepe_name());
    return 0;
}
#endif
#endif
#endif
