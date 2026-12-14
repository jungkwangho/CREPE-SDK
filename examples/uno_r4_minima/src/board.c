/* Functions callable from `crepe shell` (bound automatically by `crepe bind`).
 * Arduino API of the Renesas core: works without wiring. */
#include <stdint.h>
#include "Arduino.h"
#include "board.h"

/* Board variables: with --elf the shell reads and writes these by name
 * (counter, counter = 5, settings.mode = 3, %watch counter). */
uint32_t counter = 100;
struct settings_t {
    uint8_t on : 1;
    uint8_t mode : 3;
    uint16_t rpm;
    float gain;
} settings = { 1, 2, 300, 1.5f };
uint8_t rx[6] = { 1, 0, 3, 0, 5, 6 }; /* bytes, shown as numbers */
char name[8] = "minima";              /* text */

uint32_t counter_get(void) { return counter; }
void counter_inc(void) { counter++; }

/* Settings as one number (uses the variables above). */
uint32_t settings_sum(void) { return settings.on + settings.mode + settings.rpm + (uint32_t)settings.gain + rx[4] + (uint8_t)name[0]; }

/* On-board LED (D13) on (1) or off (0). */
void led(uint8_t on) { digitalWrite(LED_BUILTIN, on ? HIGH : LOW); }

/* GPIO as input (out=0, pull-up on) or output (out=1). */
void pin_mode(uint8_t pin, uint8_t out) { pinMode(pin, out ? OUTPUT : INPUT_PULLUP); }

void pin_write(uint8_t pin, uint8_t level) { digitalWrite(pin, level ? HIGH : LOW); }

uint8_t pin_read(uint8_t pin) { return (uint8_t)digitalRead(pin); }

/* ADC reading of A0..A5 (pin 14..19), 10 bits by default. */
uint16_t analog_raw(uint8_t pin) { return (uint16_t)analogRead(pin); }

uint32_t uptime_ms(void) { return millis(); }

void delay_ms(uint16_t ms) { delay(ms); }

int32_t add(int32_t a, int32_t b) { return a + b; }

/* Never returns: stop it with Ctrl+C or the stop button (the board resets). */
uint32_t spin(void)
{
    for (;;) {
    }
    return 0;
}

/* The crash report: crash_now(1) writes through a bad pointer; the board
 * restarts and the shell, given the ELF (F5 does), shows the line below,
 * the fault and the calls.  noipa: the address stays an argument. */
static int __attribute__((noipa)) crash_store(volatile int *p)
{
    *p = 1; return *p; /* <- the report names this line (one line: a bus
                        * fault on a write is reported at a later instruction) */
}

int crash_now(int v)
{
    return crash_store((volatile int *)0xF0000000u) + v;
}
