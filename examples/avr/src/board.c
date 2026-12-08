/* Functions callable from `crepe shell` (bound automatically by `crepe bind`).
 * Same code for the Nano (ATmega328P) and the Pro Micro (ATmega32U4); the LED
 * pin comes from platformio.ini.  Works without wiring. */
#include <stdint.h>
#include <Arduino.h>
#include "board.h"

/* %poke example: find the address with
 *   avr-nm -S .pio/build/<env>/firmware.elf | grep " counter$"
 * (AVR addresses: the low 16 bits, e.g. 0x00800123 -> 0x0123), then
 * %poke <addr> 0x78 0x56 0x34 0x12 and counter_get() returns 0x12345678. */
uint32_t counter = 100;
uint32_t counter_get(void) { return counter; }
void counter_inc(void) { counter++; }

/* On-board LED on (1) or off (0) (Pro Micro: the RX LED). */
void led(uint8_t on) { digitalWrite(BOARD_LED_PIN, (on != 0) != BOARD_LED_ACTIVE_LOW); }

/* GPIO as input (out=0, pull-up on) or output (out=1). */
void pin_mode(uint8_t pin, uint8_t out) { pinMode(pin, out ? OUTPUT : INPUT_PULLUP); }

void pin_write(uint8_t pin, uint8_t level) { digitalWrite(pin, level ? HIGH : LOW); }

uint8_t pin_read(uint8_t pin) { return (uint8_t)digitalRead(pin); }

/* Raw 10-bit ADC reading of analog channel ch (A0 = 0). */
uint16_t adc_read(uint8_t ch) { return (uint16_t)analogRead(ch); }

/* Bytes between the heap end and the stack (2 KB RAM on the 328P, 2.5 KB on the 32U4). */
uint16_t free_ram(void)
{
    extern char __heap_start, *__brkval;
    char top;
    return (uint16_t)(&top - (__brkval ? __brkval : &__heap_start));
}

uint32_t uptime_ms(void) { return millis(); }

void delay_ms(uint16_t ms) { delay(ms); }

int32_t add(int32_t a, int32_t b) { return a + b; }
