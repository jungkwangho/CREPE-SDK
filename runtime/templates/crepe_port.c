/* crepe_port.c - connects the CREPE runtime to this board's serial link.
 *
 * CREPE has ready-made ports for the Arduino and STM32Cube frameworks.  For
 * any other framework (ESP-IDF, Zephyr, pico-sdk, ...) or none, this file
 * supplies the four hooks the runtime needs.  Fill them in with your
 * platform's UART or USB serial code, then delete the #warning line.
 *
 * Then, in your code:
 *
 *     #include <crepe.h>
 *     crepe_init();          once, after the serial link is set up
 *     crepe_poll();          often: in the main loop, or in a task of its own
 *
 * The serial link: 8 data bits, no parity, 1 stop bit, at the speed of the
 * extension's crepe.baud setting (115200 by default; USB CDC ignores it).
 * Keep other output (printf, logs) off this link, or the PC sees broken
 * frames; crepe_log() sends text the shell shows.
 *
 * Optional, in platformio.ini build_flags:
 *     -D CREPE_RAM_START=0x20000000 -D CREPE_RAM_END=0x20010000
 *         the RAM range %peek and %poke may touch (off when not set on a
 *         chip CREPE does not know)
 *     -D CREPE_FRAME_MAX=64 -D CREPE_LOG=0 -D CREPE_RETAIN=0 -D CREPE_I64=0
 *         smaller RAM and flash use on small 8- and 16-bit chips
 */
#include <crepe.h>

#warning "CREPE: fill in src/crepe_port.c with this board's serial code, then delete this line"

/* One received byte (0..255), or -1 at once when none has arrived.  Never
 * wait here: crepe_poll() calls it until it returns -1. */
int16_t crepe_port_getc(void)
{
    return -1;
}

/* Send one byte, or put it in a buffer that crepe_port_flush() sends. */
void crepe_port_putc(uint8_t b)
{
    (void)b;
}

/* The end of a frame: send what crepe_port_putc() buffered.  Nothing to do
 * when crepe_port_putc() sends each byte itself. */
void crepe_port_flush(void)
{
}

/* Microseconds since start-up, wrapping around at 2^32 (the shell shows how
 * long a call ran).  Any free-running timer will do; 0 if there is none. */
uint32_t crepe_micros(void)
{
    return 0;
}

/* Example: ESP-IDF, UART0 (the USB port of a DevKit).  Move the console
 * elsewhere (menuconfig: Component config > ESP System Settings > Channel
 * for console output) or turn logging down, so logs stay off this link.
 *
 *     #include "driver/uart.h"
 *     #include "esp_timer.h"
 *
 *     void crepe_port_setup(void)          call it before crepe_init()
 *     {
 *         uart_config_t c = { .baud_rate = 115200, .data_bits = UART_DATA_8_BITS,
 *                             .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
 *                             .flow_ctrl = UART_HW_FLOWCTRL_DISABLE };
 *         uart_param_config(UART_NUM_0, &c);
 *         uart_driver_install(UART_NUM_0, 512, 0, 0, NULL, 0);
 *     }
 *     int16_t crepe_port_getc(void)
 *     {
 *         uint8_t b;
 *         return uart_read_bytes(UART_NUM_0, &b, 1, 0) == 1 ? b : -1;
 *     }
 *     void crepe_port_putc(uint8_t b) { uart_write_bytes(UART_NUM_0, (const char *)&b, 1); }
 *     void crepe_port_flush(void) {}
 *     uint32_t crepe_micros(void) { return (uint32_t)esp_timer_get_time(); }
 *
 *     void app_main(void)
 *     {
 *         crepe_port_setup();
 *         crepe_init();
 *         for (;;) {
 *             crepe_poll();
 *             vTaskDelay(1);                 let other tasks run
 *         }
 *     }
 */
