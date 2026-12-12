/* crepe_port.c - connects the CREPE runtime to this board's serial link.
 *
 * CREPE has ready-made ports for the Arduino, STM32Cube, ESP-IDF and
 * Zephyr frameworks.  For any other (pico-sdk, ...) or none, this file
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

/* A worked example of these four hooks on top of a UART driver and a USB
 * serial driver, with a task that polls: runtime/ports/espidf (ESP-IDF). */
