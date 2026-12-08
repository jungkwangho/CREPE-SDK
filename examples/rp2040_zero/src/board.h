#ifndef BOARD_H
#define BOARD_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* WS2812 on GPIO16, implemented in main.cpp with Adafruit_NeoPixel */
void board_rgb(uint8_t r, uint8_t g, uint8_t b);

uint32_t counter_get(void);
void counter_inc(void);

#ifdef __cplusplus
}
#endif
#endif
