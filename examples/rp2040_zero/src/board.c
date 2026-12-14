/* Functions callable from `crepe shell` (bound automatically by `crepe bind`).
 * Pico SDK C API (bundled with the Arduino-Pico core): works without wiring. */
#include <stdint.h>
#include "hardware/adc.h"
#include "hardware/gpio.h"
#include "pico/time.h"
#include "board.h"

/* %poke example: find the address with
 *   arm-none-eabi-gcc-nm -S .pio/build/rp2040_zero/firmware.elf | grep " counter$"
 * then %poke <addr> 0x78 0x56 0x34 0x12 and counter_get() returns 0x12345678. */
uint32_t counter = 100;
uint32_t counter_get(void) { return counter; }
void counter_inc(void) { counter++; }

/* On-board RGB LED colour, 0..255 per channel (brightness is capped in setup). */
void rgb(uint8_t r, uint8_t g, uint8_t b) { board_rgb(r, g, b); }

/* GPIO as input (out=0, pull-up on) or output (out=1). */
void pin_mode(uint8_t pin, uint8_t out)
{
    gpio_init(pin);
    gpio_set_dir(pin, out != 0);
    if (!out)
        gpio_pull_up(pin);
}

void pin_write(uint8_t pin, uint8_t level) { gpio_put(pin, level != 0); }

uint8_t pin_read(uint8_t pin) { return (uint8_t)gpio_get(pin); }

static void adc_setup(void)
{
    static uint8_t done;
    if (!done) {
        adc_init();
        adc_set_temp_sensor_enabled(true);
        done = 1;
    }
}

/* Raw 12-bit ADC reading: ch 0..3 = GPIO26..29, ch 4 = temperature sensor. */
uint16_t analog_read(uint8_t ch)
{
    adc_setup();
    if (ch < 4)
        adc_gpio_init(26u + ch);
    adc_select_input(ch);
    return adc_read();
}

/* Die temperature in degrees C (RP2040 datasheet 4.9.5; +-a few degrees). */
float temp_c(void)
{
    float v = analog_read(4) * (3.3f / 4096.0f);
    return 27.0f - (v - 0.706f) / 0.001721f;
}

uint32_t uptime_ms(void) { return to_ms_since_boot(get_absolute_time()); }

void delay_ms(uint16_t ms) { sleep_ms(ms); }

int32_t add(int32_t a, int32_t b) { return a + b; }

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
