/* Functions callable from `crepe shell` (bound automatically by `crepe bind`):
 * plain C on ESP-IDF's own drivers.  The LED pin comes from main/Kconfig.projbuild. */
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board.h"

/* %poke example: find the address with
 *   <toolchain>-nm -S build/esp_idf.elf | grep " counter$"
 * then %poke <addr> 0x78 0x56 0x34 0x12 and counter_get() returns 0x12345678. */
uint32_t counter = 100;
uint32_t counter_get(void) { return counter; }
void counter_inc(void) { counter++; }

/* On-board LED on (1) or off (0). */
void led(uint8_t on) { gpio_set_level(BOARD_LED_PIN, (on != 0) != BOARD_LED_ACTIVE_LOW); }

/* GPIO as input (out=0, pull-up on) or output (out=1). */
void pin_mode(uint8_t pin, uint8_t out)
{
    gpio_reset_pin(pin);
    gpio_set_direction(pin, out ? GPIO_MODE_INPUT_OUTPUT : GPIO_MODE_INPUT);
    if (!out)
        gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
}

void pin_write(uint8_t pin, uint8_t level) { gpio_set_level(pin, level != 0); }

uint8_t pin_read(uint8_t pin) { return (uint8_t)gpio_get_level(pin); }

/* Free heap in bytes. */
uint32_t free_heap(void) { return esp_get_free_heap_size(); }

uint32_t uptime_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* Waits without blocking other tasks (Ctrl+C stops it by resetting the board). */
void delay_ms(uint16_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

int32_t add(int32_t a, int32_t b) { return a + b; }

/* Restart the chip from the firmware (the shell reconnects). */
void restart(void) { esp_restart(); }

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

void board_init(void)
{
    gpio_reset_pin(BOARD_LED_PIN);
    gpio_set_direction(BOARD_LED_PIN, GPIO_MODE_INPUT_OUTPUT);
    led(0);
}
