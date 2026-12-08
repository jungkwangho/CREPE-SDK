/* Functions callable from `crepe shell` (bound automatically by `crepe bind`).
 * Blue Pill (STM32F103C8T6); works without wiring. */
#include <stdint.h>
#include <Arduino.h>
#include "board.h"

/* %poke example: find the address with
 *   arm-none-eabi-nm -S .pio/build/bluepill/firmware.elf | grep " counter$"
 * then %poke <addr> 0x78 0x56 0x34 0x12 and counter_get() returns 0x12345678. */
uint32_t counter = 100;
uint32_t counter_get(void) { return counter; }
void counter_inc(void) { counter++; }

/* On-board LED (PC13) on (1) or off (0). */
void led(uint8_t on) { digitalWrite(LED_BUILTIN, (on != 0) != BOARD_LED_ACTIVE_LOW); }

/* GPIO by Arduino pin number of the STM32 core's Blue Pill variant
 * (variant_PILL_F103Cx.h): PB9..PB3 = 0..6, PA15 = 7, PA12..PA8 = 8..12,
 * PB15..PB12 = 13..16, PC13 (LED) = 17, PC14 = 18, PC15 = 19,
 * PA0..PA7 = 20..27, PB0 = 28, PB1 = 29, PB10 = 30, PB11 = 31.
 * PA11/PA12 are the USB link: leave them alone.
 * As input (out=0, pull-up on) or output (out=1). */
void pin_mode(uint8_t pin, uint8_t out) { pinMode(pin, out ? OUTPUT : INPUT_PULLUP); }

void pin_write(uint8_t pin, uint8_t level) { digitalWrite(pin, level ? HIGH : LOW); }

uint8_t pin_read(uint8_t pin) { return (uint8_t)digitalRead(pin); }

/* Raw 12-bit ADC reading of PA0..PA7 (ch 0..7) or PB0/PB1 (ch 8/9). */
uint16_t adc_read(uint8_t ch)
{
    static const uint32_t pins[] = {PA0, PA1, PA2, PA3, PA4, PA5, PA6, PA7, PB0, PB1};
    return ch < sizeof pins / sizeof pins[0] ? (uint16_t)analogRead(pins[ch]) : 0;
}

/* Bytes between the heap end and the stack (20 KB RAM). */
uint32_t free_ram(void)
{
    extern void *_sbrk(int);
    char top;
    return (uint32_t)(&top - (char *)_sbrk(0));
}

uint32_t uptime_ms(void) { return millis(); }

void delay_ms(uint16_t ms) { delay(ms); }

int32_t add(int32_t a, int32_t b) { return a + b; }
