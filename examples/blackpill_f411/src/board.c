/* Functions callable from `crepe shell` (bound automatically by `crepe bind`).
 * WeAct Black Pill (STM32F411CEU6); works without wiring. */
#include <stdint.h>
#include <Arduino.h>
#include "board.h"

/* %poke example: find the address with
 *   arm-none-eabi-nm -S .pio/build/blackpill_f411/firmware.elf | grep " counter$"
 * then %poke <addr> 0x78 0x56 0x34 0x12 and counter_get() returns 0x12345678. */
uint32_t counter = 100;
uint32_t counter_get(void) { return counter; }
void counter_inc(void) { counter++; }

/* On-board LED (PC13) on (1) or off (0). */
void led(uint8_t on) { digitalWrite(LED_BUILTIN, (on != 0) != BOARD_LED_ACTIVE_LOW); }

/* The KEY button (PA0): 1 while pressed. */
uint8_t key(void) { return digitalRead(PA0) == LOW; }

/* GPIO by port and number, as the chip names it: 0x05 = PA5, 0x1C = PB12,
 * 0x2D = PC13 (the LED): port (A 0, B 1, C 2) * 16 + pin.  PA11/PA12 are the
 * USB link and PA13/PA14 the SWD pins: refused (0xFF from pin_read).
 * PC14/PC15 carry the 32 kHz crystal and PB2 is BOOT1: usable, but not free
 * on every board.  PC0..PC12 are not on this package (pin_read 0xFF).
 * As input (out=0, pull-up on) or output (out=1). */
static uint32_t pin_of(uint8_t pin)
{
    if (pin > 0x2F || pin == 0x0B || pin == 0x0C || pin == 0x0D || pin == 0x0E) return NUM_DIGITAL_PINS;
    return pinNametoDigitalPin((PinName)pin);
}

void pin_mode(uint8_t pin, uint8_t out)
{
    uint32_t p = pin_of(pin);
    if (p < NUM_DIGITAL_PINS) pinMode(p, out ? OUTPUT : INPUT_PULLUP);
}

void pin_write(uint8_t pin, uint8_t level)
{
    uint32_t p = pin_of(pin);
    if (p < NUM_DIGITAL_PINS) digitalWrite(p, level ? HIGH : LOW);
}

uint8_t pin_read(uint8_t pin)
{
    uint32_t p = pin_of(pin);
    return p < NUM_DIGITAL_PINS ? (uint8_t)digitalRead(p) : 0xFF;
}

/* Raw ADC reading of PA0..PA7 (ch 0..7) or PB0/PB1 (ch 8/9): 12-bit because
 * main.cpp calls analogReadResolution(12) (the core's default is 10).  Ch 0
 * is PA0, the KEY button with its pull-up: near full scale unless pressed. */
uint16_t adc_read(uint8_t ch)
{
    static const uint32_t pins[] = {PA0, PA1, PA2, PA3, PA4, PA5, PA6, PA7, PB0, PB1};
    return ch < sizeof pins / sizeof pins[0] ? (uint16_t)analogRead(pins[ch]) : 0;
}

/* Bytes between the heap end and the stack (128 KB RAM). */
uint32_t free_ram(void)
{
    extern void *_sbrk(int);
    char top;
    return (uint32_t)(&top - (char *)_sbrk(0));
}

/* The core clock in Hz (100 MHz on this board). */
uint32_t cpu_hz(void) { return SystemCoreClock; }

uint32_t uptime_ms(void) { return millis(); }

void delay_ms(uint16_t ms) { delay(ms); }

/* Never returns: a stop (Esc in the shell) resets the board over USB. */
void hang(void)
{
    for (;;) {
    }
}

int32_t add(int32_t a, int32_t b) { return a + b; }
