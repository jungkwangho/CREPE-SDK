/* Functions callable from `crepe shell` (bound automatically by `crepe bind`).
 * Same code for the ESP32-C3 SuperMini and the XIAO ESP32S3; the LED pin comes
 * from platformio.ini.  Uses the Arduino-ESP32 C API (esp32-hal), so it works
 * without wiring. */
#include <stdint.h>
#include "esp32-hal.h"
#include "esp_system.h"
#include "board.h"

/* %poke example: find the address with
 *   <toolchain>-nm -S .pio/build/<env>/firmware.elf | grep " counter$"
 * then %poke <addr> 0x78 0x56 0x34 0x12 and counter_get() returns 0x12345678. */
uint32_t counter = 100;
uint32_t counter_get(void) { return counter; }
void counter_inc(void) { counter++; }

/* On-board LED on (1) or off (0). */
void led(uint8_t on) { digitalWrite(BOARD_LED_PIN, (on != 0) != BOARD_LED_ACTIVE_LOW); }

/* GPIO as input (out=0, pull-up on) or output (out=1). */
void pin_mode(uint8_t pin, uint8_t out) { pinMode(pin, out ? OUTPUT : INPUT_PULLUP); }

void pin_write(uint8_t pin, uint8_t level) { digitalWrite(pin, level != 0); }

uint8_t pin_read(uint8_t pin) { return (uint8_t)digitalRead(pin); }

/* ADC input on a GPIO in millivolts (C3: GPIO0..4, S3: GPIO1..10). */
uint32_t analog_mv(uint8_t pin) { return analogReadMilliVolts(pin); }

/* Die temperature in degrees C (internal sensor, +-a few degrees). */
float temp_c(void) { return temperatureRead(); }

/* Free heap in bytes. */
uint32_t free_heap(void) { return esp_get_free_heap_size(); }

uint32_t uptime_ms(void) { return millis(); }

void delay_ms(uint16_t ms) { delay(ms); }

int32_t add(int32_t a, int32_t b) { return a + b; }

/* Try the crash report: a write to a bad address stops the board (ESP-IDF's
 * panic handler saves a core dump to flash and restarts).  When the shell
 * connects again it shows where and why it stopped: crash_store's line. */
/* noipa: the constant NULL stays an argument (a store GCC sees to NULL
 * may become a trap, reported as an illegal instruction) */
static int __attribute__((noipa)) crash_store(volatile int *p)
{
    *p = 1; /* <- the report names this line */
    return *p;
}

int crash_now(int v) { return crash_store((volatile int *)0) + v; }
