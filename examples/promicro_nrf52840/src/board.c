/* Functions callable from `crepe shell` (bound automatically by `crepe bind`).
 * Pro Micro nRF52840 (nice!nano clones); works without wiring. */
#include <stdint.h>
#include <Arduino.h>
#include "board.h"

/* %poke example: find the address with
 *   arm-none-eabi-nm -S .pio/build/promicro_nrf52840/firmware.elf | grep " counter$"
 * then %poke <addr> 0x78 0x56 0x34 0x12 and counter_get() returns 0x12345678. */
uint32_t counter = 100;
uint32_t counter_get(void) { return counter; }
void counter_inc(void) { counter++; }

/* The red LED (P0.15) on (1) or off (0); the blinking blue one is the
 * charger's, which the chip does not drive. */
void led(uint8_t on) { digitalWrite(LED_BUILTIN, on ? HIGH : LOW); }

/* GPIO by the number on the board: 6 = P0.06 ("006"), 32 + n = P1.n
 * ("100" = 32, "111" = 43).  As input (out=0, pull-up on) or output (out=1).
 * P0.13 switches the VCC pin's power on the nice!nano (low: on) and P0.18 is
 * RST: refused (0xFF from pin_read), as are numbers past P1.15. */
static uint8_t pin_ok(uint8_t pin) { return pin < 48 && pin != 13 && pin != 18; }

void pin_mode(uint8_t pin, uint8_t out)
{
    if (pin_ok(pin)) pinMode(pin, out ? OUTPUT : INPUT_PULLUP);
}

void pin_write(uint8_t pin, uint8_t level)
{
    if (pin_ok(pin)) digitalWrite(pin, level ? HIGH : LOW);
}

uint8_t pin_read(uint8_t pin) { return pin_ok(pin) ? (uint8_t)digitalRead(pin) : 0xFF; }

/* Raw 12-bit reading of AIN0..AIN7 (ch 0..7: P0.02, 0.03, 0.04, 0.05,
 * 0.28, 0.29, 0.30, 0.31; 0..3.6 V with the core's default reference). */
uint16_t adc_read(uint8_t ch)
{
    static const uint8_t pins[] = {PIN_A0, PIN_A1, PIN_A2, PIN_A3, PIN_A4, PIN_A5, PIN_A6, PIN_A7};
    return ch < sizeof pins / sizeof pins[0] ? (uint16_t)analogRead(pins[ch]) : 0;
}

/* The chip's supply (VDD, 3.3 V from its regulator) and its VDDH pin in
 * millivolts, from the ADC's own inputs (12 bits, 3.6 V full scale as
 * main.cpp sets it, with the default analogReference).  On the nice!nano
 * the battery (B+) feeds VDDH: battery_mv() is the battery's voltage when
 * the board runs from it, no divider or pin needed; on USB it reads the
 * USB supply after its diode (4.3 V measured without a battery).  Clones
 * may differ; not tested with a battery. */
uint16_t vdd_mv(void) { return (uint16_t)(analogReadVDD() * 3600u / 4096u); }

uint16_t battery_mv(void) { return (uint16_t)(analogReadVDDHDIV5() * 5u * 3600u / 4096u); }

/* The chip's temperature in degrees C (its own sensor, 0.25 degree steps). */
float temp_c(void) { return readCPUTemperature(); }

/* The core clock in Hz (64 MHz). */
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

/* The crash report: crash_now(1) writes through a bad pointer; the board
 * restarts and the shell, given the ELF (F5 does), shows the line below,
 * the fault and the calls.  noinline, noclone (this GCC has no noipa): the
 * address stays an argument. */
static int __attribute__((noinline, noclone)) crash_store(volatile int *p)
{
    *p = 1; return *p; /* <- the report names this line (one line: a bus
                        * fault on a write is reported at a later instruction) */
}

int crash_now(int v)
{
    return crash_store((volatile int *)0x30000000u) + v; /* unmapped (0xF0000000 reads as 0 here) */
}
