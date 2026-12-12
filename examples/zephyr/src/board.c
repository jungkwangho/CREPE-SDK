/* Functions callable from `crepe shell` (bound automatically by `crepe bind`):
 * plain C on Zephyr's APIs.  The LED is the devicetree's led0 alias, where
 * the board has one. */
#include <stdint.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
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
#endif

/* On-board LED on (1) or off (0); 0 when the board has none (no led0 alias). */
uint8_t led(uint8_t on)
{
#if DT_NODE_EXISTS(DT_ALIAS(led0))
    return gpio_pin_set_dt(&board_led, on != 0) == 0;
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

void board_init(void)
{
#if DT_NODE_EXISTS(DT_ALIAS(led0))
    if (gpio_is_ready_dt(&board_led))
        gpio_pin_configure_dt(&board_led, GPIO_OUTPUT_INACTIVE);
#endif
}
