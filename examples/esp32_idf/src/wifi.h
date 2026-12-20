#pragma once
#include <stdint.h>

/* Joins the network of wifi_secrets.h (and keeps trying): 0, or -1 when this
 * build has no network (no key or no wifi_secrets.h: main.c). */
int wifi_start(void);
/* The board's address once joined (0 before), for the shell: wifi_ip() */
uint32_t wifi_ip(void);
/* The transmit power, in 0.25 dBm (34 = 8.5 dBm; ESP-IDF takes 8..84):
 * set it from the shell to find what the board's antenna likes, e.g.
 * wifi_tx_power(28) for 7 dBm.  0 only reads it.  The power in effect, or
 * -1 without a network. */
int8_t wifi_tx_power(int8_t quarter_dbm);
