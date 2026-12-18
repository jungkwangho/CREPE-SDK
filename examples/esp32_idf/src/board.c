/* Functions callable from `crepe shell` (bound automatically by `crepe bind`):
 * plain C on ESP-IDF's own drivers.  The LED pin comes from platformio.ini. */
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board.h"
#include <crepe.h>

/* %poke example: find the address with
 *   <toolchain>-nm -S .pio/build/<env>/firmware.elf | grep " counter$"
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

/* Text for the shell: an ESP_LOGI line (CREPE_LOG_REDIRECT) and a crepe_logf
 * one, n times each. */
void say(uint8_t n)
{
    for (uint8_t i = 0; i < n; i++) {
        ESP_LOGI("board", "say %u (ESP_LOGI)", i);
        crepe_logf("say %u (crepe_logf), heap %lu", i, (unsigned long)esp_get_free_heap_size());
    }
}

/* Counts `counter` up `times` times, `ms` apart: a long call whose progress
 * %watch counter and the graph show while it runs (calls run on a task of
 * their own here, docs/protocol.md 5.20). */
void count_up(uint8_t times, uint16_t ms)
{
    for (uint8_t i = 0; i < times; i++) {
        vTaskDelay(pdMS_TO_TICKS(ms));
        counter++;
    }
}

/* Keeps the CPU busy for `ms` without ever waiting: the shell still
 * answers (the crepe task has the higher priority).  Over about 5 s the
 * task watchdog complains on the console; keep it short. */
void spin_ms(uint16_t ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
    while (esp_timer_get_time() < end) {
    }
}

/* Restart the chip from the firmware (the shell reconnects). */
void restart(void) { esp_restart(); }

void board_init(void)
{
    gpio_reset_pin(BOARD_LED_PIN);
    gpio_set_direction(BOARD_LED_PIN, GPIO_MODE_INPUT_OUTPUT);
    led(0);
}
