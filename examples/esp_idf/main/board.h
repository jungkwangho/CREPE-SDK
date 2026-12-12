#ifndef BOARD_H
#define BOARD_H
#include <stdint.h>
#include "sdkconfig.h"

/* main/Kconfig.projbuild (idf.py menuconfig, "CREPE example") */
#define BOARD_LED_PIN CONFIG_BOARD_LED_PIN
#ifdef CONFIG_BOARD_LED_ACTIVE_LOW
#define BOARD_LED_ACTIVE_LOW 1
#else
#define BOARD_LED_ACTIVE_LOW 0
#endif

void board_init(void);
#endif
