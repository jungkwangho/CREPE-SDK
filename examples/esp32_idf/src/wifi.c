/* Wi-Fi for the network link (main.c): a station that joins the network of
 * wifi_secrets.h and joins it again whenever it drops.  Only with the
 * project's network key (CREPE_NET, set by the build when crepe.key is
 * there) and wifi_secrets.h; otherwise wifi_start() says no. */
#include "wifi.h"
#include <crepe.h>

#if CREPE_NET && defined(__has_include)
#if __has_include("wifi_secrets.h")
#define HAVE_WIFI 1
#endif
#endif

#if HAVE_WIFI
#include <string.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "sdkconfig.h" /* CONFIG_IDF_TARGET_*: the headers above need not give it */
#include "wifi_secrets.h"

static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
    (void)arg;
    (void)base;
    (void)id;
    crepe_logf("wifi: " IPSTR, IP2STR(&e->ip_info.ip));
}

static esp_timer_handle_t retry;

static void connect_again(void *arg)
{
    (void)arg;
    esp_wifi_connect();
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        /* the reason code says why (201: network not found, 15/2: wrong
         * password or weak signal); try again in 3 s - on a timer: a handler
         * that waits holds up every other event */
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
        crepe_logf("wifi: not connected (reason %u), trying again", (unsigned)d->reason);
        esp_timer_start_once(retry, 3000 * 1000);
    }
}

/* a step that failed: said (as the shell's [log]), and wifi_start says no */
#define STEP(x)                                                              \
    do {                                                                     \
        esp_err_t e_ = (x);                                                  \
        if (e_ != ESP_OK && e_ != ESP_ERR_INVALID_STATE) {                   \
            crepe_logf("wifi: %s failed: %s", #x, esp_err_to_name(e_));      \
            return -1;                                                       \
        }                                                                    \
    } while (0)
#endif

/* one definition each, with or without a network (the Binder reads every
 * function: two definitions under #if / #else would be one too many) */
int wifi_start(void)
{
#if HAVE_WIFI
    /* once (the shell can call it too): a second run would create the
     * station interface again, which ESP-IDF stops the board for */
    static int tried, ok;
    if (tried) {
        if (!ok)
            crepe_logf("wifi: it failed at boot (see the [log] then); restart the board to try again");
        return ok ? 0 : -1;
    }
    tried = 1;
    if (nvs_flash_init() != ESP_OK) {
        STEP(nvs_flash_erase());
        STEP(nvs_flash_init());
    }
    STEP(esp_netif_init());
    STEP(esp_event_loop_create_default()); /* INVALID_STATE: the program made it */
    if (!esp_netif_create_default_wifi_sta())
        return -1;
    wifi_init_config_t c = WIFI_INIT_CONFIG_DEFAULT();
    STEP(esp_wifi_init(&c));
    const esp_timer_create_args_t t = {.callback = connect_again, .name = "wifi_retry"};
    STEP(esp_timer_create(&t, &retry));
    STEP(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    STEP(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL));
    wifi_config_t w;
    memset(&w, 0, sizeof w);
    strncpy((char *)w.sta.ssid, WIFI_SSID, sizeof w.sta.ssid);
    strncpy((char *)w.sta.password, WIFI_PASSWORD, sizeof w.sta.password);
    STEP(esp_wifi_set_mode(WIFI_MODE_STA));
    STEP(esp_wifi_set_config(WIFI_IF_STA, &w));
    STEP(esp_wifi_start());
    ok = 1;
#if CONFIG_IDF_TARGET_ESP32C3
    /* C3 SuperMini: its small antenna does better at a lower TX power
     * (user test: reason 201/200 until it was lowered) */
    esp_wifi_set_max_tx_power(34); /* 8.5 dBm */
#endif
    /* no modem sleep: the board answers at once, and it stops losing the
     * AP's beacons (bcn_timeout, reason 200).  With BLE the two share one
     * radio, and Wi-Fi has to sleep in between */
#if CREPE_NET_BLE
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#else
    esp_wifi_set_ps(WIFI_PS_NONE);
#endif
    return 0;
#else
    return -1;
#endif
}

int8_t wifi_tx_power(int8_t quarter_dbm)
{
#if HAVE_WIFI
    int8_t now = -1;
    if (quarter_dbm != 0 && esp_wifi_set_max_tx_power(quarter_dbm) != ESP_OK)
        crepe_logf("wifi: tx power %d refused (8..84, after wifi_start)", quarter_dbm);
    if (esp_wifi_get_max_tx_power(&now) != ESP_OK)
        return -1;
    return now;
#else
    (void)quarter_dbm;
    return -1;
#endif
}

uint32_t wifi_ip(void)
{
#if HAVE_WIFI
    esp_netif_ip_info_t i;
    esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!n || esp_netif_get_ip_info(n, &i) != ESP_OK)
        return 0;
    return i.ip.addr;
#else
    return 0;
#endif
}
