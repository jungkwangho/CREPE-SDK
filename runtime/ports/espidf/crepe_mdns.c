/* crepe_mdns.c - the network board on mDNS (DNS-SD), so the shell finds it by
 * name: crepe_start_tcp(port, CREPE_TCP_MDNS).
 *
 *   service   _crepe._tcp on the TCP port, instance name crepe_name()
 *             (CREPE-xxxx unless crepe_set_name() was called)
 *   host      crepe-xxxx.local (the end of the chip's MAC), unless the program
 *             started mDNS itself: then its host name stays and only the
 *             service is added
 *   TXT       k = the key ID (8 hex digits: the PC lists boards with its
 *             key first), v = the protocol version, m = the RPC manifest
 *             hash (8 hex digits)
 *
 * Needs ESP-IDF's mdns component: Arduino-ESP32 has it; an ESP-IDF project
 * adds espressif/mdns (idf_component.yml).  Without it the flag is reported
 * in the log and the TCP link works without a name.
 */
#if defined(ESP_PLATFORM) && !defined(CREPE_PORT_HOST) && !defined(__ZEPHYR__)
#include "crepe.h"

#if CREPE_ENABLED && CREPE_NET
#include <stdio.h>
#include <string.h>
#include "crepe_net.h"
#include "crepe_rpc.h"

#if defined(__has_include)
#if __has_include("mdns.h")
#define CREPE_HAVE_MDNS 1
#endif
#endif

#ifdef CREPE_HAVE_MDNS
#include "esp_mac.h"
#include "mdns.h"

static void hex8(char *o, const uint8_t *b, int n)
{
    static const char h[] = "0123456789abcdef";
    int i;
    for (i = 0; i < n; i++) {
        o[2 * i] = h[b[i] >> 4];
        o[2 * i + 1] = h[b[i] & 15];
    }
    o[2 * n] = 0;
}

int crepe_mdns_start(uint16_t port)
{
    static char k[9], m[9], host[16];
    uint8_t kid[4], mac[6];
    uint32_t hash = CREPE_ROM_U32(&RPC_MANIFEST_HASH);
    uint8_t hb[4] = {(uint8_t)(hash >> 24), (uint8_t)(hash >> 16), (uint8_t)(hash >> 8), (uint8_t)hash};
    mdns_txt_item_t txt[3];
    esp_err_t e = mdns_init();
    if (e == ESP_OK) {
        /* CREPE started it: the host name is the board's */
        esp_efuse_mac_get_default(mac);
        snprintf(host, sizeof host, "crepe-%02x%02x", mac[4], mac[5]);
        mdns_hostname_set(host);
        mdns_instance_name_set(crepe_name());
    } else if (e != ESP_ERR_INVALID_STATE) {
        crepe_logf("crepe: mDNS did not start (%d)", (int)e);
        return -1;
    } /* else the program runs mDNS: its host name stays */
    crepe_net_key_id(crepe_net_psk, kid);
    hex8(k, kid, 4);
    hex8(m, hb, 4);
    txt[0].key = "k";
    txt[0].value = k;
    txt[1].key = "v";
    txt[1].value = "1";
    txt[2].key = "m";
    txt[2].value = m;
    e = mdns_service_add(crepe_name(), "_crepe", "_tcp", port, txt, 3);
    if (e != ESP_OK) {
        crepe_logf("crepe: mDNS service not added (%d)", (int)e);
        return -1;
    }
    crepe_logf("crepe: on mDNS as %s (_crepe._tcp)", crepe_name());
    return 0;
}
#else
int crepe_mdns_start(uint16_t port)
{
    (void)port;
    crepe_logf("crepe: CREPE_TCP_MDNS needs the mdns component (ESP-IDF: add espressif/mdns)");
    return -1;
}
#endif
#endif
#endif
