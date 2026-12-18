#include <Arduino.h>
#include <crepe.h>
#include "board.h"

/* Blink the LED `times` times.  A function of a C++ file: the Binder calls it
 * through an extern "C" wrapper (src/rpc_table_cpp.cpp). */
void blink(uint8_t times)
{
    for (uint8_t i = 0; i < times; i++) {
        led(1);
        delay(150);
        led(0);
        delay(150);
    }
}

/* Text for the shell: CrepeLog is a Print whose lines are LOG frames
 * (Serial is the link CREPE talks on). */
void report(uint8_t n)
{
    for (uint8_t i = 0; i < n; i++)
        CrepeLog.printf("report %u: %lu ms since boot\n", i, (unsigned long)millis());
}

void setup()
{
    pinMode(BOARD_LED_PIN, OUTPUT);
    led(0);
    crepe_begin(115200); /* WROOM-32: UART0 baud; C3/S3: USB Serial/JTAG, ignored */
}

void loop()
{
    crepe_poll();
}
