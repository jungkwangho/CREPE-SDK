/* ESP-IDF + CREPE: crepe_start() opens the link and answers the shell from a
 * task of its own, so app_main is free for the program's own work.
 *
 * Over Wi-Fi too (docs/protocol.md 12), beside the serial link, once the
 * project has a network key and the Wi-Fi network's name:
 *   1. `crepe key new` in this folder (writes crepe.key; keep it private)
 *   2. copy wifi_secrets.example.h to src/wifi_secrets.h and fill it in
 *   3. build and upload; the shell's [log] says "wifi: <address>" and the
 *      board's mDNS name (CREPE-xxxx), then
 *      crepe shell --tcp CREPE-xxxx --key crepe.key --manifest rpc_manifest.json
 *      (or --tcp <address>:5555; mDNS comes from src/idf_component.yml)
 * Without either, the example is the serial one.
 *
 * Over BLE too (docs/protocol.md 12.6): the esp32c3_ble environment
 * turns NimBLE on; with the key, the board advertises as CREPE-xxxx and
 *   crepe shell --ble --key crepe.key --manifest rpc_manifest.json
 * finds it. */
#include <crepe.h>
#include "board.h"
#include "wifi.h"
#if CREPE_NET && CREPE_NET_BLE
#include "nvs_flash.h"
#endif

void app_main(void)
{
    board_init();
    crepe_start(115200);
#if CREPE_NET /* crepe_start_tcp needs the key: without one it is an error */
    if (wifi_start() == 0)
        crepe_start_tcp(5555, CREPE_TCP_MDNS);
#endif
#if CREPE_NET && CREPE_NET_BLE
    /* the radio keeps its calibration in NVS */
    if (nvs_flash_init() != ESP_OK) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    crepe_start_ble(NULL);
#endif
}
