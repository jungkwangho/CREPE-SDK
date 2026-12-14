/* Functions callable from `crepe shell` (bound automatically by `crepe bind`):
 * plain C on Zephyr's APIs.  The LED is the devicetree's led0 alias, else an
 * RGB LED (led-strip alias, lit white: the RP2040-Zero's WS2812 on GPIO16,
 * -b rp2040_zero), where the board has one. */
#include <stdint.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <crepe.h>
#include "board.h"

/* %poke example: find the address with `crepe symbols build/zephyr/zephyr.elf counter`,
 * then %poke <addr> 0x78 0x56 0x34 0x12 and counter_get() returns 0x12345678. */
uint32_t counter = 100;
uint32_t counter_get(void) { return counter; }
void counter_inc(void) { counter++; }

#if DT_NODE_EXISTS(DT_ALIAS(led0))
static const struct gpio_dt_spec board_led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#elif DT_NODE_EXISTS(DT_ALIAS(led_strip)) && defined(CONFIG_LED_STRIP)
#define BOARD_LED_STRIP 1
static const struct device *const board_strip = DEVICE_DT_GET(DT_ALIAS(led_strip));
#endif

/* On-board LED on (1) or off (0); 0 when the board has none (no led0 or
 * led-strip alias) or the LED did not take it. */
uint8_t led(uint8_t on)
{
#if DT_NODE_EXISTS(DT_ALIAS(led0))
    return gpio_pin_set_dt(&board_led, on != 0) == 0;
#elif defined(BOARD_LED_STRIP)
    /* dim white: full brightness is glaring this close */
    struct led_rgb px = { .r = on ? 32 : 0, .g = on ? 32 : 0, .b = on ? 32 : 0 };
    return device_is_ready(board_strip) && led_strip_update_rgb(board_strip, &px, 1) == 0;
#else
    (void)on;
    return 0;
#endif
}

uint32_t uptime_ms(void) { return (uint32_t)k_uptime_get(); }

/* Waits without blocking other threads (Ctrl+C stops it by resetting the board). */
void delay_ms(uint16_t ms) { k_msleep(ms); }

int32_t add(int32_t a, int32_t b) { return a + b; }

/* n log lines of 200 characters, sent back to back: the shell shows them
 * all (a burst bigger than the USB CDC buffer, review #12 M1). */
void log_burst(uint8_t n)
{
    char line[200];
    for (uint8_t i = 0; i < n; i++) {
        for (int k = 0; k < (int)sizeof line; k++)
            line[k] = (char)('a' + (k + i) % 26);
        line[0] = (char)('0' + i % 10);
        crepe_log(line, sizeof line);
    }
}

/* Restart the chip from the firmware (the shell reconnects). */
void restart(void) { sys_reboot(SYS_REBOOT_COLD); }

/* The crash report: crash_now(1) writes through a bad pointer.  On
 * Cortex-M (RP2040, UNO R4; CONFIG_CREPE_CRASH_DUMP) the board restarts and
 * the shell, given the ELF (F5 does), shows the line below, the fault and
 * the calls.  Zephyr on the ESP32 chips keeps no report, and there the
 * write to this address does not fault (user test, C3): crash_now returns
 * v.  The ESP32 crash report is in examples/esp32 and examples/esp_idf. */
static int __attribute__((noinline)) crash_store(volatile int *p)
{
    *p = 1; return *p; /* <- the report names this line (one line: a bus
                        * fault on a write is reported at a later instruction) */
}

int crash_now(int v)
{
    return crash_store((volatile int *)0xF0000000u) + v;
}

void board_init(void)
{
#if DT_NODE_EXISTS(DT_ALIAS(led0))
    if (gpio_is_ready_dt(&board_led))
        gpio_pin_configure_dt(&board_led, GPIO_OUTPUT_INACTIVE);
#elif defined(BOARD_LED_STRIP)
    led(0);
#endif
}
