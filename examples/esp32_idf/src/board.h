#ifndef BOARD_H
#define BOARD_H
#include <stdint.h>

#ifndef BOARD_LED_PIN
#define BOARD_LED_PIN 2
#endif
#ifndef BOARD_LED_ACTIVE_LOW
#define BOARD_LED_ACTIVE_LOW 0
#endif

void board_init(void);
#endif
